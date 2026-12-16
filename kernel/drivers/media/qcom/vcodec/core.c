// SPDX-License-Identifier: GPL-2.0-only
/*
 * Driver entry and the core start state machine (design §4.3, §7.1).
 * Probe takes the resources and the firmware region, then brings the core
 * up: power, firmware, VPU boot. HFI SYS_INIT is work package A (sys_init);
 * until it is set the core stays BOOTING after the VPU boot, and until the
 * HFI queues exist (also package A) the VPU boot itself waits. A start that
 * fails leaves the device registered in FAILED (D4): one WARN when it enters
 * FAILED and one when it leaves; the retries between are silent and wait out
 * a backoff from 1 s doubling to 60 s, checked on demand, never polled.
 * The media device and its State property are work package D.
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

/* The VPU boot needs the HFI queue table, which work package A sets up. */
static int do_boot(vcodec_core*core,bool*booted){
	*booted=false;
	if(core->steps&&core->steps->boot){
		*booted=true;
		return core->steps->boot(core);
	}
	if(!core->queue_iova)return 0;
	*booted=true;
	return core->soc->vpu->boot(core);
}

static const char*firmware_name(vcodec_core*core){
	if(core->fw.remote&&core->fw.remote->firmware_name)return core->fw.remote->firmware_name;
	return core->platform.firmware?:core->soc->firmware;
}

void vcodec_core_fail(vcodec_core*core,int error){
	if(!core||!core->soc)return;
	if(core->state!=VCODEC_CORE_FAILED){
		core->backoff_ms=RETRY_FIRST_MS;
		if(error==ENOENT||error==ENOTDIR)
			dev_warn(core->dev,"%s video codec unavailable: firmware %s missing",core->soc->name,firmware_name(core));
		else dev_warn(core->dev,"%s video codec failed to start with firmware %s: %s",core->soc->name,firmware_name(core),strerror(error));
	}else core->backoff_ms=MIN(core->backoff_ms*2U,RETRY_MAX_MS);
	core->state=VCODEC_CORE_FAILED;
	core->error=error;
	core->retry_at_ms=now_ms(core)+core->backoff_ms;
}

void vcodec_core_sys_error(vcodec_core*core,int error){
	if(!core)return;
	core->sys_errors++;
	/* One line per error; the SFR dump and the recovery come with work package F (design §8). */
	if(core->dev)dev_warn(core->dev,"firmware system error %d: video codec stopped",error);
	if(core->media)media_device_fail(core->media,ESHUTDOWN);
	vcodec_core_fail(core,error);
}

int vcodec_core_start(vcodec_core*core){
	bool was_failed,booted=false;
	int r;
	if(!core||!core->soc||!core->soc->vpu)return EINVAL;
	switch(core->state){
		case VCODEC_CORE_BOOTING:
		case VCODEC_CORE_ON:
		case VCODEC_CORE_COLLAPSED:return 0;
		case VCODEC_CORE_RECOVERING:return EAGAIN;
		default:break;
	}
	was_failed=core->state==VCODEC_CORE_FAILED;
	if(was_failed&&now_ms(core)<core->retry_at_ms)return EAGAIN;
	if((r=do_power_on(core)))goto fail;
	if((r=do_firmware_load(core)))goto power_off;
	if((r=do_boot(core,&booted)))goto unload;
	if(booted&&core->sys_init&&(r=core->sys_init(core)))goto unload;
	if(was_failed)dev_warn(core->dev,"%s video codec recovered with firmware %s",core->soc->name,firmware_name(core));
	core->error=0,core->backoff_ms=0,core->retry_at_ms=0;
	core->state=booted&&core->sys_init?VCODEC_CORE_ON:VCODEC_CORE_BOOTING;
	if(!booted)dev_info(core->dev,"%s firmware %s authenticated; the VPU boot waits for the HFI queues",
		core->soc->name,firmware_name(core));
	else if(!core->sys_init)dev_info(core->dev,"%s VPU booted with firmware %s; HFI init pending",core->soc->name,firmware_name(core));
	return 0;
unload:
	do_firmware_unload(core);
power_off:
	do_power_off(core);
fail:
	if(r==EPROBE_DEFER){
		/* Not a failure of the codec: storage or a provider is not there yet. */
		if(!was_failed)core->state=VCODEC_CORE_OFF;
		return r;
	}
	vcodec_core_fail(core,r);
	return r;
}

void vcodec_core_stop(vcodec_core*core){
	if(!core)return;
	if(core->state!=VCODEC_CORE_OFF&&core->state!=VCODEC_CORE_FAILED){
		do_firmware_unload(core);
		do_power_off(core);
	}
	core->state=VCODEC_CORE_OFF;
}

/* Unused until VIDEO_QCOM_VCODEC_CORE registers the driver; still type-checked. */
__attribute__((unused)) static int vcodec_probe(device*dev){
	vcodec_core*core=dev?dev->data:NULL;
	fdt tree;
	int r;
	if(!core||!(tree=device_get_fdt(dev)))return ENODEV;
	memzero(core,sizeof(*core));
	core->dev=dev;
	if((r=vcodec_of_parse(tree,dev->of.node,&core->platform)))return r;
	if(!(core->soc=core->platform.soc)||!core->soc->vpu)return ENODEV;
	if(!dev->res||dev->res->length<core->soc->vpu->regs_min){
		dev_warn(dev,"register window too small for %s",core->soc->vpu->name);
		return EINVAL;
	}
	core->regs=(uint8_t*)(uintptr_t)dev->res->base;
	core->regs_size=(size_t)dev->res->length;
	if((r=vcodec_resources_get(core)))return r==ENOENT?ENODEV:r;
	if((r=vcodec_firmware_get(core)))goto put_resources;
	/* Anything but a deferral leaves the device registered, FAILED or up. */
	if((r=vcodec_core_start(core))!=EPROBE_DEFER)return 0;
	vcodec_firmware_put(core);
put_resources:
	vcodec_resources_put(core);
	return r;
}

__attribute__((unused)) static int vcodec_remove(device*dev){
	vcodec_core*core=dev?dev->data:NULL;
	if(!core)return EINVAL;
	vcodec_core_stop(core);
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
