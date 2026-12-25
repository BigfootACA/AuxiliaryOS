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
 * property are work package D.
 *
 * Recovery (design §8): a runtime system error takes the core down in
 * fail_work, every session failed and every job the firmware held ended,
 * then recover_work brings it up again 10 ms, 100 ms and 1 s later; the
 * core stays RECOVERING in between, the media device "recovering" after a
 * FirmwareCrashed event. Up again, the media device recovers (Recovered);
 * after the third failure the core is FAILED with that error, and the next
 * session's start retries it after the backoff.
 *
 * Idle power collapse (design §11): a session holds the core from its
 * first Configure to its close (vcodec_core_use, vcodec_core_release);
 * users counts the holds. Once none is held for 2 s, and no closed session
 * waits for a halt, collapse_work sends the collapse command, waits for
 * PC_READY and WFI, and powers off: COLLAPSED, the firmware still loaded.
 * The next hold powers on and rewrites the boot registers. While collapsed
 * nothing is sent and the interrupt is not read (hfi.collapsed). A collapse
 * or a wake that fails is a system error. users is atomic: a hold is taken
 * under core->lock with the start, released without it (close may run
 * under core->lock in the halt); the collapse rechecks it under core->lock.
 */
#define TAG "qcom-vcodec"
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<errno.h>
#include<stdio.h>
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

/* Idle time before a power collapse (design §11, §16 item 5). */
#define IDLE_COLLAPSE_MS 2000U

/* Recovery attempts after a runtime system error (design §8). */
static const unsigned recover_delay_ms[]={10,100,1000};

/*
 * Crashes in a row that are still recovered, each within STABLE_MS of the
 * bring-up before it; the next one leaves the core FAILED for good.
 */
#define CRASHES_MAX 3U
#define STABLE_MS 60000U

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

/*
 * TrustZone's view of the VPU around a power collapse, as Linux keeps it
 * (venus_set_hw_state, venus/firmware.c:57-66; iris_set_hw_state,
 * iris/iris_firmware.c:337-342): Venus with id 0, Iris with its PAS id.
 * Venus resumes before every venus_run, the first included
 * (venus_power_on, hfi_venus.c:666-690, through hfi_core_resume,
 * venus/core.c:144,527), and a resume refused with EINVAL is no error
 * there; Iris only around a collapse (iris_hfi_common.c:147-211). A
 * selftest's steps stand in for TrustZone, or leave it out.
 */
static int set_remote_state(vcodec_core*core,bool resume){
	bool venus=core->soc->hfi==VCODEC_HFI_GEN1;
	uint32_t id=venus?0U:core->soc->pas_id;
	int r;
	if(core->steps)r=core->steps->set_state?core->steps->set_state(core,resume,id):0;
	else r=vcodec_firmware_set_state(resume,id);
	dev_debug(core->dev,"TrustZone %s, id %u: %d",resume?"resume":"suspend",id,r);
	if(r==EINVAL&&resume&&venus)return 0;
	if(r)dev_warn(core->dev,"TrustZone %s of the VPU refused: %s",resume?"resume":"suspend",strerror(r));
	return r;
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
	mutex_lock_uninterruptible(&core->pub_lock);
	if(core->media)media_device_fail(core->media,error);
	mutex_unlock(&core->pub_lock);
	if(error==ENOENT||error==ENOTDIR)
		dev_warn(core->dev,"%s video codec unavailable: firmware %s missing",core->soc->name,firmware_name(core));
	else dev_warn(core->dev,"%s video codec failed to start with firmware %s: %s",core->soc->name,firmware_name(core),strerror(error));
}

/* The SFR bytes a system error line carries (design §8): the start of the firmware's own reason. */
#define SFR_LOG_BYTES 128U

/* The text after the SFR's size word, up to its NUL, printable bytes only; empty without one. */
static void sfr_text(vcodec_core*core,char*out,size_t cap){
	const volatile uint8_t*text;
	size_t n=0;
	if(core->sfr_mem){
		text=(const volatile uint8_t*)core->sfr_mem+sizeof(uint32_t);
		for(;n+1<cap&&n<SFR_LOG_BYTES;n++){
			uint8_t c=text[n];
			if(!c)break;
			out[n]=c>=0x20&&c<0x7f?(char)c:'.';
		}
	}
	out[n]=0;
}

#define CAUSE_BYTES 64U

/* What the error came from, once: the step that failed, else the command no answer came for. */
static void error_cause(vcodec_core*core,int error,char*out,size_t cap){
	const char*step=__atomic_exchange_n(&core->fail_step,NULL,__ATOMIC_ACQ_REL);
	uint32_t cmd=__atomic_exchange_n(&core->hfi.timed_out,0,__ATOMIC_ACQ_REL);
	const char*name;
	out[0]=0;
	if(step)snprintf(out,cap," (%s failed)",step);
	else if(error==ETIMEDOUT&&cmd){
		name=core->hfi_ops&&core->hfi_ops->cmd_name?core->hfi_ops->cmd_name(cmd):NULL;
		if(name)snprintf(out,cap," (cmd=%s unanswered)",name);
		else snprintf(out,cap," (cmd=%#x unanswered)",cmd);
	}
}

/* Before the teardown: the SFR goes with the queue memory. */
static void sys_error_line(vcodec_core*core,int error){
	char sfr[SFR_LOG_BYTES+1],cause[CAUSE_BYTES];
	if(!core->dev)return;
	error_cause(core,error,cause,sizeof(cause));
	sfr_text(core,sfr,sizeof(sfr));
	dev_warn(core->dev,"firmware system error %d%s: video codec stopped%s%s",error,cause,sfr[0]?"; SFR: ":"",sfr);
}

/* The transport takes the interrupt once it runs; before, a powered VPU only has it cleared. */
static bool vcodec_irq(unsigned irq,void*arg){
	vcodec_core*core=arg;
	(void)irq;
	/* Collapsed: the VPU is off, its registers are not read. */
	if(__atomic_load_n(&core->hfi.collapsed,__ATOMIC_ACQUIRE))return true;
	if(__atomic_load_n(&core->hfi.running,__ATOMIC_ACQUIRE))vcodec_hfi_irq(core);
	else if(core->powered)(void)core->vpu->irq_status(core);
	return true;
}

/* The handler is registered while the core is started, from before power on. */
static int irq_activate(vcodec_core*core){
	int r;
	if(!core->irq_valid||core->irq_active)return 0;
	if((r=irq_register(core->irq,vcodec_irq,core,"qcom-vcodec"))){
		dev_warn(core->dev,"interrupt %u: %s",core->irq,strerror(r));
		return r;
	}
	if((r=irq_set_type(core->irq,(irq_type)core->irq_flow))){
		dev_warn(core->dev,"interrupt %u trigger %u: %s",core->irq,core->irq_flow,strerror(r));
		(void)irq_unregister_handler(core->irq,vcodec_irq,core);
		return r;
	}
	core->irq_active=true;
	irq_enable(core->irq);
	dev_debug(core->dev,"interrupt %u registered as qcom-vcodec",core->irq);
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

static void recover_work(work_struct*work);
static void collapse_work(work_struct*work);

/* The idle delay; a selftest may see it and wait longer, to run the work itself. */
static uint64_t idle_delay(vcodec_core*core){
	uint64_t ms=IDLE_COLLAPSE_MS;
	if(core->steps&&core->steps->idle_delay)ms=core->steps->idle_delay(core,ms);
	return ms;
}

/* No session holds the core: it collapses once that lasts the idle time. */
static void arm_collapse(vcodec_core*core){
	(void)mod_delayed_work(system_wq,&core->collapse_work,idle_delay(core));
}

/* The next attempt's delay; a selftest may see it and wait longer, to run the work itself. */
static uint64_t recover_delay(vcodec_core*core){
	uint64_t ms=recover_delay_ms[core->recover_tries];
	if(core->steps&&core->steps->recover_delay)ms=core->steps->recover_delay(core,ms);
	return ms;
}

/* Crashed again soon after each of the last recoveries: down, FAILED for good, one ERROR line. */
static void give_up(vcodec_core*core,int error){
	char sfr[SFR_LOG_BYTES+1],cause[CAUSE_BYTES];
	uintn_t flags;
	error_cause(core,error,cause,sizeof(cause));
	sfr_text(core,sfr,sizeof(sfr));
	teardown(core);
	vcodec_inst_vpu_halted(core);
	flags=spinlock_lock_irqsave(&core->state_lock);
	core->state=VCODEC_CORE_FAILED;
	core->error=error;
	core->given_up=true;
	spinlock_unlock_irqrestore(&core->state_lock,flags);
	mutex_lock_uninterruptible(&core->pub_lock);
	if(core->media)media_device_fail(core->media,error);
	mutex_unlock(&core->pub_lock);
	dev_error(core->dev,"firmware system error %d%s: video codec crashed %u times within %u s of starting, giving up%s%s",
		error,cause,core->crash_streak,STABLE_MS/1000U,sfr[0]?"; SFR: ":"",sfr);
}

/* A runtime system error: one WARN, everything down, then the recovery after its first delay. */
static void fail_work(work_struct*work){
	vcodec_core*core=container_of(work,vcodec_core,fail_work);
	int error;
	uintn_t flags;
	mutex_lock_uninterruptible(&core->lock);
	flags=spinlock_lock_irqsave(&core->state_lock);
	error=core->state==VCODEC_CORE_RECOVERING&&core->live?core->error:0;
	spinlock_unlock_irqrestore(&core->state_lock,flags);
	if(error){
		core->crash_streak=now_ms(core)-core->up_at_ms<STABLE_MS?core->crash_streak+1:1;
		if(core->crash_streak>CRASHES_MAX)give_up(core,error);
		else{
			sys_error_line(core,error);
			teardown(core);
			/* Halted: the buffers the firmware held can go (review item 5). */
			vcodec_inst_vpu_halted(core);
			core->recover_tries=0;
			queue_delayed_work(system_wq,&core->recover_work,recover_delay(core));
		}
	}
	mutex_unlock(&core->lock);
}

void vcodec_core_init(vcodec_core*core){
	if(!core)return;
	spinlock_init(&core->state_lock);
	mutex_init(&core->lock,"vcodec-core");
	mutex_init(&core->map_lock,"vcodec-map");
	mutex_init(&core->inst_lock,"vcodec-inst");
	mutex_init(&core->pub_lock,"vcodec-pub");
	mutex_init(&core->hfi.send_lock,"vcodec-hfi-send");
	mutex_init(&core->hfi.session_lock,"vcodec-hfi-sessions");
	spinlock_init(&core->hfi.lock);
	INIT_WORK(&core->fail_work,fail_work);
	INIT_DELAYED_WORK(&core->recover_work,recover_work);
	INIT_DELAYED_WORK(&core->collapse_work,collapse_work);
}

/*
 * The media device's State and Events follow the core (review G1-1): every
 * publication is under pub_lock. A crash publishes "recovering" once per
 * crash generation (crash_gen, bumped under state_lock on the way to
 * RECOVERING); a bring-up publishes "on" only if the core is still ON with
 * no crash since it began, and "recovering" for a crash that came before
 * the media device existed.
 */
static void publish_crash(vcodec_core*core,unsigned gen,int error){
	mutex_lock_uninterruptible(&core->pub_lock);
	if(core->media&&gen>core->pub_gen){
		media_device_recovering(core->media,error);
		core->pub_gen=gen;
	}
	mutex_unlock(&core->pub_lock);
}

static void publish_up(vcodec_core*core,unsigned gen){
	vcodec_core_state state;
	unsigned now;
	uintn_t flags;
	int error;
	mutex_lock_uninterruptible(&core->pub_lock);
	flags=spinlock_lock_irqsave(&core->state_lock);
	state=core->state;
	now=core->crash_gen;
	error=core->error;
	spinlock_unlock_irqrestore(&core->state_lock,flags);
	if(core->media&&state==VCODEC_CORE_ON&&now==gen)media_device_recover(core->media);
	else if(core->media&&state==VCODEC_CORE_RECOVERING&&now>core->pub_gen){
		media_device_recovering(core->media,error);
		core->pub_gen=now;
	}
	mutex_unlock(&core->pub_lock);
}

#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
/* Selftests: run after a bring-up succeeded, before the media device hears of it. */
void(*vcodec_test_up_hook)(vcodec_core*core);
#endif

static void up_hook(vcodec_core*core){
#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
	if(vcodec_test_up_hook)vcodec_test_up_hook(core);
#else
	(void)core;
#endif
}

void vcodec_core_sys_error(vcodec_core*core,int error){
	bool warn=false,work=false,booting=false;
	unsigned gen=0;
	uintn_t flags;
	if(!core)return;
	__atomic_add_fetch(&core->sys_errors,1,__ATOMIC_RELAXED);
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
				gen=++core->crash_gen;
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
	/*
	 * State.power: recovering, FirmwareCrashed on Events, when the recovery
	 * follows; failed without a state machine. A start (or a recovery
	 * attempt) that sees it settles the state itself.
	 */
	if(work)publish_crash(core,gen,error);
	else if(warn&&!booting){
		mutex_lock_uninterruptible(&core->pub_lock);
		if(core->media)media_device_fail(core->media,ESHUTDOWN);
		mutex_unlock(&core->pub_lock);
	}
	/* Every session fails now; what the firmware holds stays mapped until the VPU is halted. */
	if(work||(warn&&!booting))vcodec_inst_sys_error(core,error);
	if(work){
		queue_work(system_wq,&core->fail_work);
		return;
	}
	if(!warn)return;
	if(!booting&&!enter_failed(core,error))return;
	/* Outside the state machine (selftests) or while booting: no recovery, the start reports it. */
	sys_error_line(core,error);
}

/*
 * BOOTING to ON, core->lock held: interrupt, power, firmware, transport,
 * VPU boot and SYS_INIT. On an error everything is down again and the
 * state still BOOTING, for the caller to settle.
 */
static int bring_up(vcodec_core*core){
	uintn_t flags;
	int r;
	if((r=irq_activate(core)))return r;
	if((r=do_power_on(core)))goto irq_off;
	if((r=do_firmware_load(core)))goto power_off;
	if((r=do_hfi_open(core)))goto unload;
	/* Venus resumes before every boot (venus_power_on); Iris boots right after the PAS one. */
	if(core->soc->hfi==VCODEC_HFI_GEN1&&(r=set_remote_state(core,true)))goto close;
	if((r=do_boot(core))||(r=do_sys_init(core)))goto close;
	flags=spinlock_lock_irqsave(&core->state_lock);
	if(!(r=core->boot_error)){
		core->error=0,core->backoff_ms=0,core->retry_at_ms=0;
		core->state=VCODEC_CORE_ON;
		core->live=true;
	}
	spinlock_unlock_irqrestore(&core->state_lock,flags);
	if(!r){
		__atomic_store_n(&core->fail_step,NULL,__ATOMIC_RELEASE);
		core->up_at_ms=now_ms(core);
		return 0;
	}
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
	return r;
}

/* RECOVERING: up again (the media device recovers), the next attempt later, or FAILED after the last. */
static void recover_work(work_struct*work){
	vcodec_core*core=container_of(to_delayed_work(work),vcodec_core,recover_work);
	uintn_t flags;
	bool recovering;
	unsigned gen;
	int r;
	mutex_lock_uninterruptible(&core->lock);
	flags=spinlock_lock_irqsave(&core->state_lock);
	/* Stopped meanwhile: nothing to bring back. */
	if((recovering=core->state==VCODEC_CORE_RECOVERING)){
		core->state=VCODEC_CORE_BOOTING;
		core->boot_error=0;
	}
	gen=core->crash_gen;
	spinlock_unlock_irqrestore(&core->state_lock,flags);
	if(!recovering){
		mutex_unlock(&core->lock);
		return;
	}
	if(!(r=bring_up(core))){
		dev_warn(core->dev,"%s video codec recovered with firmware %s",core->soc->name,firmware_name(core));
		up_hook(core);
		publish_up(core,gen);
		if(!__atomic_load_n(&core->users,__ATOMIC_ACQUIRE))arm_collapse(core);
	}else if(++core->recover_tries<ARRAY_SIZE(recover_delay_ms)){
		set_state(core,VCODEC_CORE_RECOVERING);
		queue_delayed_work(system_wq,&core->recover_work,recover_delay(core));
	}else{
		/* The last attempt: FAILED with its one WARN; a new session retries after the backoff. */
		set_state(core,VCODEC_CORE_RECOVERING);
		vcodec_core_fail(core,core->boot_error?:r);
	}
	mutex_unlock(&core->lock);
}

/*
 * COLLAPSED to ON, core->lock held: power, TrustZone resume, then the boot
 * registers; the firmware stayed loaded. Linux venus_resume runs
 * venus_run, CTRL_INIT included (hfi_venus.c:533-557), and Iris
 * iris_vpu_boot_firmware, after the resume (iris_hfi_common.c:182-186).
 */
static int wake_locked(vcodec_core*core){
	int r;
	if(!(r=do_power_on(core))&&!(r=set_remote_state(core,true))&&!(r=do_boot(core))){
		__atomic_store_n(&core->hfi.collapsed,false,__ATOMIC_RELEASE);
		set_state(core,VCODEC_CORE_ON);
		return 0;
	}
	/* It did not come back: a system error (design §11, §8); the caller waits for the recovery. */
	__atomic_store_n(&core->fail_step,"wake",__ATOMIC_RELEASE);
	vcodec_hfi_sys_error(core,r==EAGAIN?ETIMEDOUT:r);
	return EAGAIN;
}

/* ON to COLLAPSED, core->lock held: the collapse command, PC_READY and WFI, then power off. */
#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
/* Selftests: runs in a collapse once the VPU is ready for it, before the state changes. */
void(*vcodec_test_collapse_hook)(vcodec_core*core);
#endif

/* Closes or reopens the transport around a suspend; a send or doorbell in flight ends first. */
static void set_suspending(vcodec_core*core,bool on){
	mutex_lock_uninterruptible(&core->hfi.send_lock);
	__atomic_store_n(&core->hfi.suspending,on,__ATOMIC_RELEASE);
	mutex_unlock(&core->hfi.send_lock);
}

/*
 * ON to COLLAPSED, core->lock held: the collapse command, PC_READY and WFI,
 * then power off. A system error may land meanwhile without core->lock (the
 * HFI worker): the state changes to COLLAPSED only from ON, under
 * state_lock, and otherwise the collapse yields to the recovery that error
 * queued (review F r2 R2-2).
 */
static int collapse_locked(vcodec_core*core){
	uintn_t flags;
	bool on;
	int r;
	/* Its timeout is the collapse's failure, reported once by collapse_work, not a timeout streak (review G2-2). */
	__atomic_store_n(&core->hfi.streak_off,true,__ATOMIC_RELEASE);
	r=core->hfi_ops->sys_power_collapse(core);
	__atomic_store_n(&core->hfi.streak_off,false,__ATOMIC_RELEASE);
	if(r||(r=core->vpu->prepare_collapse(core)))return r;
#if defined(CONFIG_FULL_SELFTEST)&&CONFIG_FULL_SELFTEST
	if(vcodec_test_collapse_hook)vcodec_test_collapse_hook(core);
#endif
	/* Ready: TrustZone suspends the VPU before its power goes (venus_power_off, iris_hfi_pm_suspend). */
	set_suspending(core,true);
	if((r=set_remote_state(core,false))){
		set_suspending(core,false);
		return r;
	}
	flags=spinlock_lock_irqsave(&core->state_lock);
	if((on=core->state==VCODEC_CORE_ON))core->state=VCODEC_CORE_COLLAPSED;
	spinlock_unlock_irqrestore(&core->state_lock,flags);
	/* collapsed, which the interrupt handler reads too, takes over from here. */
	if(on)__atomic_store_n(&core->hfi.collapsed,true,__ATOMIC_RELEASE);
	set_suspending(core,false);
	if(!on)return 0;
	do_power_off(core);
	return 0;
}

static vcodec_core_state get_state(vcodec_core*core){
	vcodec_core_state state;
	uintn_t flags=spinlock_lock_irqsave(&core->state_lock);
	state=core->state;
	spinlock_unlock_irqrestore(&core->state_lock,flags);
	return state;
}

/* Idle for the idle time: collapse, unless held again, failed or stopped meanwhile. */
static void collapse_work(work_struct*work){
	vcodec_core*core=container_of(to_delayed_work(work),vcodec_core,collapse_work);
	bool zombies;
	int r=0;
	mutex_lock_uninterruptible(&core->lock);
	mutex_lock_uninterruptible(&core->inst_lock);
	zombies=core->zombies!=NULL;
	mutex_unlock(&core->inst_lock);
	if(get_state(core)==VCODEC_CORE_ON&&core->live&&!zombies&&!__atomic_load_n(&core->users,__ATOMIC_ACQUIRE))
		r=collapse_locked(core);
	mutex_unlock(&core->lock);
	/* A collapse that fails is a system error (design §11, §8). */
	if(r){
		__atomic_store_n(&core->fail_step,"power collapse",__ATOMIC_RELEASE);
		vcodec_hfi_sys_error(core,r==EAGAIN?ETIMEDOUT:r);
	}
}

/* The start state machine under core->lock: up, woken, or why not. */
static int start_locked(vcodec_core*core){
	bool was_failed;
	unsigned gen;
	uintn_t flags;
	int r=0;
	if(core->offline)return ESHUTDOWN;
	flags=spinlock_lock_irqsave(&core->state_lock);
	switch(core->state){
		case VCODEC_CORE_ON:r=-1;break;
		case VCODEC_CORE_COLLAPSED:r=-2;break;
		case VCODEC_CORE_BOOTING:case VCODEC_CORE_RECOVERING:r=EAGAIN;break;
		/* Given up: nothing starts it again until the device is bound again. */
		case VCODEC_CORE_FAILED:
			if(core->given_up)r=core->error?:EIO;
			else if(now_ms(core)<core->retry_at_ms)r=EAGAIN;
			break;
		default:break;
	}
	was_failed=core->state==VCODEC_CORE_FAILED;
	/* BOOTING before any side effect: a system error from here on is the start's to report. */
	if(!r){
		core->state=VCODEC_CORE_BOOTING;
		core->boot_error=0;
	}
	gen=core->crash_gen;
	spinlock_unlock_irqrestore(&core->state_lock,flags);
	if(r==-2)return wake_locked(core);
	if(r)return r<0?0:r;
	if((r=bring_up(core)))goto fail;
	if(was_failed)dev_warn(core->dev,"%s video codec recovered with firmware %s",core->soc->name,firmware_name(core));
	dev_info(core->dev,"%s video codec ready: firmware %s, %s",core->soc->name,firmware_name(core),
		core->fw_version[0]?core->fw_version:"version unknown");
	/* The media device appears with the first start and stays, failed or on, until remove. */
	up_hook(core);
	if((r=vcodec_media_up(core)))dev_warn(core->dev,"%s video codec: media device not registered: %s",
		core->soc->name,strerror(r));
	/* On, unless a system error came since the bring-up: then it is recovering. */
	publish_up(core,gen);
	return 0;
fail:
	if(r==EPROBE_DEFER){
		/* Not a failure of the codec: storage or a provider is not there yet. */
		set_state(core,was_failed?VCODEC_CORE_FAILED:VCODEC_CORE_OFF);
		return r;
	}
	/* A retry that fails again stays FAILED: silent, the backoff doubles. */
	if(was_failed)set_state(core,VCODEC_CORE_FAILED);
	if(core->boot_error){
		/* A system error during this start said so already: FAILED with its error, silently. */
		(void)enter_failed(core,core->boot_error);
	}else vcodec_core_fail(core,r);
	return r;
}

int vcodec_core_start(vcodec_core*core){
	int r;
	if(!core||!core->soc||!core->vpu||!core->hfi_ops)return EINVAL;
	mutex_lock_uninterruptible(&core->lock);
	/* Up with no session holding it (probe): collapsed after the idle time. */
	if(!(r=start_locked(core))&&!__atomic_load_n(&core->users,__ATOMIC_ACQUIRE))arm_collapse(core);
	mutex_unlock(&core->lock);
	return r;
}

int vcodec_core_use(vcodec_core*core,bool*held){
	int r;
	if(!core||!held||!core->soc||!core->vpu||!core->hfi_ops)return EINVAL;
	mutex_lock_uninterruptible(&core->lock);
	if(!(r=start_locked(core))&&!*held){
		__atomic_add_fetch(&core->users,1,__ATOMIC_ACQ_REL);
		*held=true;
		/* A collapse due from before is not wanted now; one already running rechecks the holds under core->lock. */
		cancel_delayed_work(&core->collapse_work);
	}
	mutex_unlock(&core->lock);
	return r;
}

void vcodec_core_release(vcodec_core*core,bool*held){
	if(!core||!held||!*held)return;
	*held=false;
	if(!__atomic_sub_fetch(&core->users,1,__ATOMIC_ACQ_REL))arm_collapse(core);
}

void vcodec_core_stop(vcodec_core*core){
	if(!core)return;
	mutex_lock_uninterruptible(&core->lock);
	if(core->live)teardown(core);
	set_state(core,VCODEC_CORE_OFF);
	/* Halted: the buffers the firmware held can go (review item 5). */
	vcodec_inst_vpu_halted(core);
	mutex_unlock(&core->lock);
	/* A system error's teardown or a recovery still queued finds the core stopped and does nothing. */
	cancel_work_sync(&core->fail_work);
	cancel_delayed_work_sync(&core->recover_work);
	cancel_delayed_work_sync(&core->collapse_work);
}

void vcodec_core_offline(vcodec_core*core){
	if(!core)return;
	mutex_lock_uninterruptible(&core->lock);
	core->offline=true;
	mutex_unlock(&core->lock);
	vcodec_inst_sys_error(core,ESHUTDOWN);
	vcodec_core_stop(core);
}

void vcodec_core_online(vcodec_core*core){
	if(!core)return;
	mutex_lock_uninterruptible(&core->lock);
	core->offline=false;
	mutex_unlock(&core->lock);
}

static int handoff_offline(device_handoff_offline*hook){
	vcodec_core_offline(container_of(hook,vcodec_core,handoff_offline));
	return 0;
}

static int handoff_online(device_handoff_offline*hook){
	vcodec_core_online(container_of(hook,vcodec_core,handoff_offline));
	return 0;
}

/* The offline hook halted the VPU; an open session may still map its buffers. */
static int handoff_stop(device*dev){
	vcodec_core*core=dev->data;
	return !core||core->live||!core->offline?EBUSY:0;
}

static int handoff_get(vcodec_core*core){
	int r;
	core->handoff_offline=(device_handoff_offline){
		.name=core->dev->id,.offline=handoff_offline,.online=handoff_online,.consumer=true,
	};
	if((r=device_handoff_offline_register(&core->handoff_offline)))return r;
	if((r=device_dma_handoff_register(&core->handoff,core->dev,handoff_stop)))
		(void)device_handoff_offline_unregister(&core->handoff_offline);
	return r;
}

/* EBUSY while a handoff is under way. */
static int handoff_put(vcodec_core*core){
	int r;
	if(core->handoff_offline.registered&&(r=device_handoff_offline_unregister(&core->handoff_offline)))return r;
	return core->handoff.dev?device_dma_handoff_unregister(&core->handoff):0;
}

static int irq_get(vcodec_core*core){
	irq_type type;
	unsigned irq;
	int r;
	if((r=of_irq_get(&core->dev->of,0,&irq,&type))){
		dev_warn(core->dev,"no interrupt: %s",strerror(r));
		return r;
	}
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
	if((r=vcodec_core_start(core))!=EPROBE_DEFER){
		if(!(r=handoff_get(core)))return 0;
		vcodec_core_stop(core);
		vcodec_media_down(core);
	}
	irq_put(core);
put_firmware:
	vcodec_firmware_put(core);
put_resources:
	vcodec_resources_put(core);
	return r;
}

__attribute__((unused)) static int vcodec_remove(device*dev){
	vcodec_core*core=dev?dev->data:NULL;
	int r;
	if(!core)return EINVAL;
	if((r=handoff_put(core)))return r;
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
