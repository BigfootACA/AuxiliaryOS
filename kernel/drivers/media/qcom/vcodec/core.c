// SPDX-License-Identifier: GPL-2.0-only
/*
 * Driver entry and the core start state machine (design §4.3, §7.1).
 * Probe takes the resources, the firmware region and the interrupt, then
 * brings the core up: power, firmware, HFI queues and transport, VPU boot,
 * SYS_INIT and the image version, and the core is ON. A start that fails
 * leaves the device registered in FAILED (D4); so does a firmware system
 * error, once a work item has taken the interrupt, the transport, the
 * firmware and power down. core->lock serialises those transitions, and
 * the state is only read or written under state_lock, as the HFI worker
 * reports system errors. Either way one WARN marks entering FAILED and one leaving it; the
 * retries between are silent and wait out a backoff from 1 s doubling to
 * 60 s, checked on demand, never polled. The media device and its State
 * property are work package D, recovery is F.
 */
#define TAG "qcom-vcodec"
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<errno.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/core/irq.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/of-match.h>
#include<kernel/media/core.h>
#include<kernel/time/timer.h>
#include"vcodec-internal.h"

#define RETRY_FIRST_MS 1000U
#define RETRY_MAX_MS 60000U

static uint64_t now_ms(vcodec_core*core){
	if(core->steps&&core->steps->now_ms)return core->steps->now_ms();
	return timer_read_milliseconds();
}

static int do_power_on(vcodec_core*core){
	if(core->steps&&core->steps->power_on)return core->steps->power_on(core);
	return vcodec_power_on(core);
}

static void do_power_off(vcodec_core*core){
	if(core->steps&&core->steps->power_off)core->steps->power_off(core);
	else vcodec_power_off(core);
}

static int do_firmware_load(vcodec_core*core){
	if(core->steps&&core->steps->firmware_load)return core->steps->firmware_load(core);
	return vcodec_firmware_load(core);
}

static void do_firmware_unload(vcodec_core*core){
	if(core->steps&&core->steps->firmware_unload)core->steps->firmware_unload(core);
	else vcodec_firmware_unload(core);
}

/* Queue memory and the transport (hfi.c) before the VPU boot, which points the firmware at them. */
static int do_hfi_open(vcodec_core*core){
	int r;
	if(core->steps&&core->steps->hfi_open)return core->steps->hfi_open(core);
	if((r=vcodec_hfi_memory_get(core)))return r;
	if((r=vcodec_hfi_init(core)))vcodec_hfi_memory_put(core);
	return r;
}

/* The host side of the transport stops; the memory the VPU reads stays until it is halted. */
static void do_hfi_close(vcodec_core*core){
	if(core->steps&&core->steps->hfi_close){
		core->steps->hfi_close(core);
		return;
	}
	vcodec_hfi_deinit(core);
}

/* After the VPU is halted (firmware unloaded, power off): its queue memory can go. */
static void do_hfi_free(vcodec_core*core){
	if(core->steps&&core->steps->hfi_free){
		core->steps->hfi_free(core);
		return;
	}
	if(!core->steps||!core->steps->hfi_open)vcodec_hfi_memory_put(core);
}

static int do_boot(vcodec_core*core){
	if(core->steps&&core->steps->boot)return core->steps->boot(core);
	return core->vpu->boot(core);
}

/* SYS_INIT, then the image version, which only names the firmware. */
static int do_sys_init(vcodec_core*core){
	int r;
	if(core->steps&&core->steps->sys_init)return core->steps->sys_init(core);
	if((r=core->hfi_ops->sys_init(core)))return r;
	r=core->hfi_ops->sys_image_version(core);
	if(r==ESHUTDOWN)return r;
	if(r)dev_debug(core->dev,"image version not answered: %d",r);
	return 0;
}

static const char*firmware_name(vcodec_core*core){
	if(core->fw.remote&&core->fw.remote->firmware_name)return core->fw.remote->firmware_name;
	return core->platform.firmware?:core->soc->firmware;
}

/* The state is written under its lock: the HFI worker writes it too. */
static void set_state(vcodec_core*core,vcodec_core_state state){
	uintn_t flags=spinlock_lock_irqsave(&core->state_lock);
	core->state=state;
	spinlock_unlock_irqrestore(&core->state_lock,flags);
}

/*
 * The one way into FAILED: true when the core enters it now (the caller
 * then logs its one WARN), false when it already was FAILED (silent, the
 * backoff doubles).
 */
static bool enter_failed(vcodec_core*core,int error){
	bool entering;
	uintn_t flags=spinlock_lock_irqsave(&core->state_lock);
	entering=core->state!=VCODEC_CORE_FAILED;
	core->backoff_ms=entering?RETRY_FIRST_MS:MIN(core->backoff_ms*2U,RETRY_MAX_MS);
	core->state=VCODEC_CORE_FAILED;
	core->error=error;
	core->retry_at_ms=now_ms(core)+core->backoff_ms;
	spinlock_unlock_irqrestore(&core->state_lock,flags);
	return entering;
}

void vcodec_core_fail(vcodec_core*core,int error){
	if(!core||!core->soc||!enter_failed(core,error))return;
	if(core->media)media_device_fail(core->media,error);
	if(error==ENOENT||error==ENOTDIR)
		dev_warn(core->dev,"%s video codec unavailable: firmware %s missing",core->soc->name,firmware_name(core));
	else dev_warn(core->dev,"%s video codec failed to start with firmware %s: %s",core->soc->name,firmware_name(core),strerror(error));
}

static void sys_error_line(vcodec_core*core,int error){
	if(core->dev)dev_warn(core->dev,"firmware system error %d: video codec stopped",error);
}

/* The transport takes the interrupt once it runs; before, a powered VPU only has it cleared. */
static bool vcodec_irq(unsigned irq,void*arg){
	vcodec_core*core=arg;
	(void)irq;
	if(__atomic_load_n(&core->hfi.running,__ATOMIC_ACQUIRE))vcodec_hfi_irq(core);
	else if(core->powered)(void)core->vpu->irq_status(core);
	return true;
}

/* The handler is registered while the core is started, from before power on. */
static int irq_activate(vcodec_core*core){
	int r;
	if(!core->irq_valid||core->irq_active)return 0;
	if((r=irq_register(core->irq,vcodec_irq,core,"qcom-vcodec")))return r;
	if((r=irq_set_type(core->irq,(irq_type)core->irq_flow))){
		(void)irq_unregister_handler(core->irq,vcodec_irq,core);
		return r;
	}
	core->irq_active=true;
	irq_enable(core->irq);
	return 0;
}

/*
 * Before the transport and its workqueue go: no handler may run, or be
 * running, that could queue work on them. Unregistering waits for one
 * that is (irq_unregister_handler synchronises with its dispatch).
 */
static void irq_quiesce(vcodec_core*core){
	if(core->steps&&core->steps->irq_quiesce){
		core->steps->irq_quiesce(core);
		return;
	}
	if(!core->irq_active)return;
	irq_disable(core->irq);
	(void)irq_unregister_handler(core->irq,vcodec_irq,core);
	core->irq_active=false;
}

/* A started core down in order: interrupt, transport, firmware, power. Under core->lock. */
static void teardown(vcodec_core*core){
	irq_quiesce(core);
	do_hfi_close(core);
	do_firmware_unload(core);
	do_power_off(core);
	do_hfi_free(core);
	core->live=false;
}

/* A runtime system error: everything down, then FAILED with its one WARN. */
static void fail_work(work_struct*work){
	vcodec_core*core=container_of(work,vcodec_core,fail_work);
	int error;
	uintn_t flags;
	mutex_lock(&core->lock);
	flags=spinlock_lock_irqsave(&core->state_lock);
	error=core->state==VCODEC_CORE_RECOVERING&&core->live?core->error:0;
	spinlock_unlock_irqrestore(&core->state_lock,flags);
	if(error){
		teardown(core);
		if(enter_failed(core,error))sys_error_line(core,error);
		/* Halted: the buffers the firmware held can go (review item 5). */
		vcodec_inst_vpu_halted(core);
	}
	mutex_unlock(&core->lock);
}

void vcodec_core_init(vcodec_core*core){
	if(!core)return;
	spinlock_init(&core->state_lock);
	mutex_init(&core->lock,"vcodec-core");
	mutex_init(&core->map_lock,"vcodec-map");
	mutex_init(&core->inst_lock,"vcodec-inst");
	INIT_WORK(&core->fail_work,fail_work);
}

void vcodec_core_sys_error(vcodec_core*core,int error){
	bool warn=false,work=false,booting=false;
	uintn_t flags;
	if(!core)return;
	__atomic_add_fetch(&core->sys_errors,1,__ATOMIC_RELAXED);
	if(core->media)media_device_fail(core->media,ESHUTDOWN);
	flags=spinlock_lock_irqsave(&core->state_lock);
	switch(core->state){
		case VCODEC_CORE_BOOTING:
			/* The start sees its waiters fail and unwinds; this is what it reports. */
			if(!core->boot_error)core->boot_error=error,warn=true;
			booting=true;
			break;
		case VCODEC_CORE_ON:case VCODEC_CORE_COLLAPSED:
			if(core->live){
				/* Not FAILED until the teardown is done: a start waits (EAGAIN). */
				core->state=VCODEC_CORE_RECOVERING;
				core->error=error;
				work=true;
				break;
			}
			/* fall through */
		case VCODEC_CORE_OFF:
			/* A transport run without the state machine (selftests): FAILED at once. */
			warn=true;
			break;
		default:
			break;
	}
	spinlock_unlock_irqrestore(&core->state_lock,flags);
	/* Every session fails now; what the firmware holds stays mapped until the VPU is halted. */
	if(work||(warn&&!booting))vcodec_inst_sys_error(core,error);
	if(work){
		queue_work(system_wq,&core->fail_work);
		return;
	}
	if(!warn)return;
	if(!booting&&!enter_failed(core,error))return;
	/* The SFR dump and the recovery come with work package F (design §8). */
	sys_error_line(core,error);
}

int vcodec_core_start(vcodec_core*core){
	bool was_failed;
	uintn_t flags;
	int r=0;
	if(!core||!core->soc||!core->vpu||!core->hfi_ops)return EINVAL;
	mutex_lock(&core->lock);
	flags=spinlock_lock_irqsave(&core->state_lock);
	switch(core->state){
		case VCODEC_CORE_ON:case VCODEC_CORE_COLLAPSED:r=-1;break;
		case VCODEC_CORE_BOOTING:case VCODEC_CORE_RECOVERING:r=EAGAIN;break;
		case VCODEC_CORE_FAILED:if(now_ms(core)<core->retry_at_ms)r=EAGAIN;break;
		default:break;
	}
	was_failed=core->state==VCODEC_CORE_FAILED;
	/* BOOTING before any side effect: a system error from here on is the start's to report. */
	if(!r){
		core->state=VCODEC_CORE_BOOTING;
		core->boot_error=0;
	}
	spinlock_unlock_irqrestore(&core->state_lock,flags);
	if(r){
		mutex_unlock(&core->lock);
		return r<0?0:r;
	}
	if((r=irq_activate(core)))goto fail;
	if((r=do_power_on(core)))goto irq_off;
	if((r=do_firmware_load(core)))goto power_off;
	if((r=do_hfi_open(core)))goto unload;
	if((r=do_boot(core))||(r=do_sys_init(core)))goto close;
	flags=spinlock_lock_irqsave(&core->state_lock);
	if(!(r=core->boot_error)){
		core->error=0,core->backoff_ms=0,core->retry_at_ms=0;
		core->state=VCODEC_CORE_ON;
		core->live=true;
	}
	spinlock_unlock_irqrestore(&core->state_lock,flags);
	if(r)goto close;
	if(was_failed)dev_warn(core->dev,"%s video codec recovered with firmware %s",core->soc->name,firmware_name(core));
	dev_info(core->dev,"%s video codec ready: firmware %s, %s",core->soc->name,firmware_name(core),
		core->fw_version[0]?core->fw_version:"version unknown");
	/* The media device appears with the first start and stays, failed or on, until remove. */
	if((r=vcodec_media_up(core)))dev_warn(core->dev,"%s video codec: media device not registered: %s",
		core->soc->name,strerror(r));
	mutex_unlock(&core->lock);
	return 0;
close:
	/* The VPU may have booted: halt it before its queue memory goes. */
	irq_quiesce(core);
	do_hfi_close(core);
	do_firmware_unload(core);
	do_power_off(core);
	do_hfi_free(core);
	goto irq_off;
unload:
	do_firmware_unload(core);
power_off:
	do_power_off(core);
irq_off:
	irq_quiesce(core);
fail:
	if(r==EPROBE_DEFER){
		/* Not a failure of the codec: storage or a provider is not there yet. */
		set_state(core,was_failed?VCODEC_CORE_FAILED:VCODEC_CORE_OFF);
		mutex_unlock(&core->lock);
		return r;
	}
	/* A retry that fails again stays FAILED: silent, the backoff doubles. */
	if(was_failed)set_state(core,VCODEC_CORE_FAILED);
	if(core->boot_error){
		/* A system error during this start said so already: FAILED with its error, silently. */
		(void)enter_failed(core,core->boot_error);
	}else vcodec_core_fail(core,r);
	mutex_unlock(&core->lock);
	return r;
}

void vcodec_core_stop(vcodec_core*core){
	if(!core)return;
	mutex_lock(&core->lock);
	if(core->live)teardown(core);
	set_state(core,VCODEC_CORE_OFF);
	/* Halted: the buffers the firmware held can go (review item 5). */
	vcodec_inst_vpu_halted(core);
	mutex_unlock(&core->lock);
	/* A system error's teardown still queued finds the core stopped and does nothing. */
	cancel_work_sync(&core->fail_work);
}

static int irq_get(vcodec_core*core){
	irq_type type;
	unsigned irq;
	int r;
	if((r=of_irq_get(&core->dev->of,0,&irq,&type)))return r;
	core->irq=irq;
	core->irq_flow=(unsigned)type;
	core->irq_valid=true;
	return 0;
}

static void irq_put(vcodec_core*core){
	irq_quiesce(core);
	core->irq_valid=false;
}

/* Unused until VIDEO_QCOM_VCODEC_CORE registers the driver; still type-checked. */
__attribute__((unused)) static int vcodec_probe(device*dev){
	vcodec_core*core=dev?dev->data:NULL;
	fdt tree;
	int r;
	if(!core||!(tree=device_get_fdt(dev)))return ENODEV;
	memzero(core,sizeof(*core));
	core->dev=dev;
	vcodec_core_init(core);
	if((r=vcodec_of_parse(tree,dev->of.node,&core->platform)))return r;
	if(!(core->soc=core->platform.soc)||!(core->vpu=core->soc->vpu))return ENODEV;
	core->hfi_ops=core->soc->hfi==VCODEC_HFI_GEN1?&vcodec_hfi_gen1_ops:&vcodec_hfi_gen2_ops;
	if(!dev->res||dev->res->length<core->vpu->regs_min){
		dev_warn(dev,"register window too small for %s",core->vpu->name);
		return EINVAL;
	}
	core->regs=(uint8_t*)(uintptr_t)dev->res->base;
	core->regs_size=(size_t)dev->res->length;
	if((r=vcodec_resources_get(core)))return r==ENOENT?ENODEV:r;
	if((r=vcodec_firmware_get(core)))goto put_resources;
	if((r=irq_get(core)))goto put_firmware;
	/* Anything but a deferral leaves the device registered, FAILED or up. */
	if((r=vcodec_core_start(core))!=EPROBE_DEFER)return 0;
	irq_put(core);
put_firmware:
	vcodec_firmware_put(core);
put_resources:
	vcodec_resources_put(core);
	return r;
}

__attribute__((unused)) static int vcodec_remove(device*dev){
	vcodec_core*core=dev?dev->data:NULL;
	if(!core)return EINVAL;
	vcodec_core_stop(core);
	vcodec_media_down(core);
	irq_put(core);
	vcodec_firmware_put(core);
	vcodec_resources_put(core);
	return 0;
}

#ifdef CONFIG_VIDEO_QCOM_VCODEC_CORE
static of_match vcodec_driver_matches[]={
	{"qcom,sdm845-venus",NULL},
	{"qcom,sdm845-venus-v2",NULL},
	{"qcom,sm8550-iris",NULL},
	{"qcom,sm8650-iris",NULL},
	{"qcom,sm8750-iris",NULL},
	{"qcom,sdm845-vidc",NULL},
	{"qcom,sm8750-vidc-v2",NULL},
	{NULL,NULL},
};

static driver vcodec_driver={
	.id="qcom-vcodec",
	.name="Qualcomm video codec (Venus/Iris)",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(vcodec_core),
	.of=vcodec_driver_matches,
	.features={.mmio=true,.irq=true,.manual_power=true},
	.probe=vcodec_probe,
	.remove=vcodec_remove,
	.iommu_sources=vcodec_iommu_sources,
};

REGISTER_DRIVER(vcodec_driver);
#endif
