// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "suspend"
#include<errno.h>
#include<limits.h>
#include<string.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/device-pm.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/reboot.h>
#include<kernel/task/handoff.h>
#include<kernel/task/task-api.h>
#include<kernel/time/clockevent.h>
#include<kernel/time/timer.h>
#include<irqflags.h>
#include<platform.h>
#include"suspend-private.h"

#define PREPARE_MS 1000U
#define SAFETY_MS 30000U
#define RETRY_MS 500U
#define MAX_RETRY_MS 8000U
#define DEVICE_PHASE_MS 5000U
#define TRANSITION_MS 10000U

static wait_queue suspend_wait=wait_queue_initiator("suspend");
static suspend_status status;
static bool backend_enabled;
static bool worker_ready;
static uint64_t controller;
static uint64_t retry_at;
static unsigned retry_ms=RETRY_MS;
static unsigned inhibitors;
static enum suspend_reason interrupted;
static uint64_t transition_ms=TRANSITION_MS;

REGISTER_EARLY_CMDLINE(s2idle_backend){
	.key="s2idle_backend",
	.type=cmd_cb_bool,
	.target.boolean=&backend_enabled,
	.val_len=sizeof(backend_enabled),
};

#ifdef CONFIG_SELFTEST
static void(*test_prepared)(void);
static void(*test_sample)(sched_handoff*,bool);

void suspend_test_hooks(void(*prepared)(void),void(*sample)(sched_handoff*,bool)){
	__atomic_store_n(&test_prepared,prepared,__ATOMIC_RELEASE);
	__atomic_store_n(&test_sample,sample,__ATOMIC_RELEASE);
}

unsigned suspend_test_inhibitors(void){
	unsigned value;
	uintn_t flags=spinlock_lock_irqsave(&wake_lock);
	value=inhibitors;
	spinlock_unlock_irqrestore(&wake_lock,flags);
	return value;
}

void suspend_test_transition_ms(uint64_t ms){
	__atomic_store_n(&transition_ms,ms?:TRANSITION_MS,__ATOMIC_RELEASE);
}

void suspend_test_retry_reset(void){
	uintn_t flags=spinlock_lock_irqsave(&wake_lock);
	retry_ms=RETRY_MS;
	retry_at=0;
	suspend_changed_locked(SUSPEND_NONE);
	spinlock_unlock_irqrestore(&wake_lock,flags);
}
#endif

bool suspend_wake_irq_configured(void){
#if defined(__aarch64__)
	return backend_enabled;
#else
	return false;
#endif
}

bool suspend_wake_irq_enabled(void){
	return suspend_wake_irq_configured()&&!kern_reboot_watchdog_enabled();
}

static bool supported_locked(void){
	return suspend_wake_irq_enabled()&&worker_ready&&wake_irq_count&&clockevent_is_initialized();
}

void suspend_changed_locked(enum suspend_reason reason){
	if(reason==SUSPEND_RTC&&status.rtc_events<INT64_MAX)status.rtc_events++;
	if(status.seq<INT64_MAX)status.seq++;
	if(status.seq==INT64_MAX||wake_epoch_value==UINT64_MAX){
		status.autosleep=false;
		reason=SUSPEND_ERROR;
	}
	if(reason==SUSPEND_SOURCE_LOST&&!wake_irq_count)status.autosleep=false;
	if((status.phase==SUSPEND_PREPARING||status.phase==SUSPEND_IDLE)&&
		reason&&!__atomic_load_n(&interrupted,__ATOMIC_RELAXED)){
		__atomic_store_n(&interrupted,reason,__ATOMIC_RELEASE);
#if defined(__aarch64__)
		asm volatile("dsb ishst":::"memory");
#endif
		cpu_send();
	}
	if(worker_ready)wait_queue_wake_all(&suspend_wait);
}

static suspend_status snapshot_locked(void){
	status.active=wake_active_locked();
	status.supported=supported_locked();
	return status;
}

void suspend_get_status(suspend_status*out){
	uintn_t flags=spinlock_lock_irqsave(&wake_lock);
	*out=snapshot_locked();
	spinlock_unlock_irqrestore(&wake_lock,flags);
}

int suspend_start(uint64_t owner,const bool*gone){
	uintn_t flags=spinlock_lock_irqsave(&wake_lock);
	int r=0;
	if(!owner)r=EINVAL;
	else if(gone&&*gone)r=ECONNRESET;
	else if(!supported_locked())r=EOPNOTSUPP;
	else if(controller&&controller!=owner)r=EBUSY;
	else if(status.seq==INT64_MAX||wake_epoch_value==UINT64_MAX)r=EOVERFLOW;
	else if(!status.autosleep){
		controller=owner;
		status.autosleep=true;
		suspend_changed_locked(SUSPEND_NONE);
	}
	spinlock_unlock_irqrestore(&wake_lock,flags);
	return r;
}

static void stop_locked(uint64_t owner){
	if(controller&&(!owner||controller==owner)){
		controller=0;
		status.autosleep=false;
		suspend_changed_locked(SUSPEND_DISABLED);
	}
}

void suspend_stop(uint64_t owner){
	uintn_t flags=spinlock_lock_irqsave(&wake_lock);
	stop_locked(owner);
	spinlock_unlock_irqrestore(&wake_lock,flags);
}

void suspend_disconnect(uint64_t owner,bool*gone){
	uintn_t flags=spinlock_lock_irqsave(&wake_lock);
	*gone=true;
	stop_locked(owner);
	spinlock_unlock_irqrestore(&wake_lock,flags);
}

int suspend_inhibit_timeout(uint64_t timeout_ms){
	uint64_t deadline=timeout_ms?timer_read_milliseconds()+timeout_ms:0;
	int r=0;
	uintn_t flags=spinlock_lock_irqsave(&wake_lock);
	inhibitors++;
	suspend_changed_locked(SUSPEND_CONFLICT);
	while(status.phase!=SUSPEND_AWAKE){
		uint64_t wait=0;
		if(deadline){
			uint64_t now=timer_read_milliseconds();
			if(now>=deadline){r=ETIMEDOUT;break;}
			wait=deadline-now;
		}
		(void)sched_handoff_wait_uninterruptible(&suspend_wait,&wake_lock,&flags,wait);
	}
	spinlock_unlock_irqrestore(&wake_lock,flags);
	return r;
}

void suspend_inhibit(void){
	(void)suspend_inhibit_timeout(0);
}

int suspend_inhibit_transition(void){
	return suspend_inhibit_timeout(__atomic_load_n(&transition_ms,__ATOMIC_ACQUIRE));
}

void suspend_allow(void){
	uintn_t flags=spinlock_lock_irqsave(&wake_lock);
	inhibitors--;
	suspend_changed_locked(SUSPEND_NONE);
	spinlock_unlock_irqrestore(&wake_lock,flags);
}

static bool cancelled(void*arg){
	(void)arg;
	return __atomic_load_n(&interrupted,__ATOMIC_ACQUIRE)!=SUSPEND_NONE;
}

static int enter_idle(sched_handoff*handoff,uint64_t deadline){
	uint64_t now=timer_read_milliseconds();
	if(now>=deadline)return ETIMEDOUT;
	int r=sched_handoff_begin(handoff,deadline-now);
	if(r)return r;
	now=timer_read_milliseconds();
	if(now>=deadline)return ETIMEDOUT;
	return sched_handoff_freeze_until(handoff,deadline,cancelled,NULL);
}

static void suspend_cycle(uint64_t epoch){
	uint64_t started=0;
	bool entered=false,stopped=false;
	enum suspend_reason reason=SUSPEND_NONE;
	sched_handoff*handoff=NULL;
	device_pm_report devices;
	/* Devices quiesce while every task and workqueue still runs. */
	device_pm_cycle*pm=device_pm_suspend_all(DEVICE_PHASE_MS,cancelled,NULL,&devices);
	int error=pm?0:devices.error?:EIO;
	if(pm){
		handoff=sched_handoff_prepare();
		error=handoff?enter_idle(handoff,timer_read_milliseconds()+PREPARE_MS):(errno?:ENOMEM);
	}
#ifdef CONFIG_SELFTEST
	void(*prepared)(void)=__atomic_load_n(&test_prepared,__ATOMIC_ACQUIRE);
	void(*sample)(sched_handoff*,bool)=__atomic_load_n(&test_sample,__ATOMIC_ACQUIRE);
	if(!error&&prepared)prepared();
#endif
	uintn_t flags=spinlock_lock_irqsave(&wake_lock);
	reason=__atomic_load_n(&interrupted,__ATOMIC_RELAXED);
	if(!reason&&!pm)reason=SUSPEND_DEVICE;
	if(!reason&&(!status.autosleep||inhibitors))reason=inhibitors?SUSPEND_CONFLICT:SUSPEND_DISABLED;
	if(!reason&&(!supported_locked()||!wake_armed_count))reason=SUSPEND_SOURCE_LOST;
	if(!reason&&(wake_active_locked()||wake_epoch_value!=epoch))reason=SUSPEND_HELD;
	if(!reason&&error)
		reason=error==ETIMEDOUT?SUSPEND_FREEZE_TIMEOUT:error==EBUSY?SUSPEND_CONFLICT:SUSPEND_ERROR;
	if(!reason){
		started=timer_read_milliseconds();
		entered=true;
		status.phase=SUSPEND_IDLE;
		status.entries++;
		suspend_changed_locked(SUSPEND_NONE);
	}
	spinlock_unlock_irqrestore(&wake_lock,flags);

	if(entered){
		uint64_t safety=started+SAFETY_MS;
		clockevent_set_deadline(safety);
		arch_local_irq_enable();
#ifdef CONFIG_SELFTEST
		if(sample)sample(handoff,false);
#endif
		for(;;){
			if(cancelled(NULL)||timer_read_milliseconds()>=safety)break;
			cpu_wait();
		}
#ifdef CONFIG_SELFTEST
		if(sample)sample(handoff,true);
#endif
	}

	flags=spinlock_lock_irqsave(&wake_lock);
	if(entered)
		reason=__atomic_load_n(&interrupted,__ATOMIC_RELAXED)?:SUSPEND_SAFETY_TIMEOUT;
	if(reason==SUSPEND_SAFETY_TIMEOUT)status.autosleep=false;
	status.phase=SUSPEND_RESUMING;
	suspend_changed_locked(SUSPEND_NONE);
	spinlock_unlock_irqrestore(&wake_lock,flags);

	if(handoff){
		sched_handoff_cancel(handoff);
		sched_handoff_destroy(handoff);
	}
	/* Thawed: device resume may again use workqueues and other tasks. */
	if(pm)(void)device_pm_resume_all(pm,&devices);
	flags=spinlock_lock_irqsave(&wake_lock);
	if(entered){
		status.resumes++;
		uint64_t duration=timer_read_milliseconds()-started;
		status.idle_ms+=MIN(duration,INT64_MAX-status.idle_ms);
	}else status.aborts++;
	switch(reason){
		case SUSPEND_RTC:error=entered?0:EAGAIN;break;
		case SUSPEND_HELD:error=EAGAIN;break;
		case SUSPEND_DISABLED:error=ECANCELED;break;
		case SUSPEND_CONFLICT:error=EBUSY;break;
		case SUSPEND_SOURCE_LOST:error=ENODEV;break;
		case SUSPEND_FREEZE_TIMEOUT:
		case SUSPEND_SAFETY_TIMEOUT:error=ETIMEDOUT;break;
		case SUSPEND_DEVICE:error=devices.error?:EIO;break;
		default:error=error?:EIO;
	}
	strlcpy(status.last_device,devices.device[0]?devices.device:devices.resume_device,sizeof(status.last_device));
	status.device_resume_errors=devices.resume_errors;
	status.device_skipped=devices.skipped;
	/* A device in an unknown state must not be cycled again on its own. */
	if(devices.resume_errors&&status.autosleep)status.autosleep=false,stopped=true;
	status.reason=reason;
	status.error=error;
	status.entered=entered;
	status.phase=SUSPEND_AWAKE;
	retry_at=timer_read_milliseconds()+retry_ms;
	retry_ms=error?MIN(retry_ms*2,MAX_RETRY_MS):RETRY_MS;
	suspend_changed_locked(SUSPEND_NONE);
	suspend_status result=snapshot_locked();
	spinlock_unlock_irqrestore(&wake_lock,flags);
	if(stopped)log_warn("autosleep stopped: %s failed to resume",devices.resume_device);
	suspend_bus_publish(&result,true);
}

static int suspend_worker(void*arg){
	(void)arg;
	uint64_t published=UINT64_MAX;
	uintn_t flags=spinlock_lock_irqsave(&wake_lock);
	for(;;){
		suspend_status current=snapshot_locked();
		if(current.seq!=published){
			published=current.seq;
			spinlock_unlock_irqrestore(&wake_lock,flags);
			suspend_bus_reap();
			suspend_bus_publish(&current,false);
			flags=spinlock_lock_irqsave(&wake_lock);
			continue;
		}
		uint64_t now=timer_read_milliseconds(),delay=0;
		if(current.autosleep&&current.supported&&!current.active&&!inhibitors&&wake_armed_count&&
			current.cycle<INT64_MAX&&wake_epoch_value<UINT64_MAX){
			if(now>=retry_at){
				uint64_t epoch=wake_epoch_value;
				status.cycle++;
				status.phase=SUSPEND_PREPARING;
				__atomic_store_n(&interrupted,SUSPEND_NONE,__ATOMIC_RELAXED);
				suspend_changed_locked(SUSPEND_NONE);
				spinlock_unlock_irqrestore(&wake_lock,flags);
				suspend_cycle(epoch);
				flags=spinlock_lock_irqsave(&wake_lock);
				continue;
			}
			delay=retry_at-now;
		}
		(void)sched_handoff_wait_uninterruptible(&suspend_wait,&wake_lock,&flags,delay);
	}
	return 0;
}

static void suspend_init(void){
	int r=suspend_bus_init();
	if(r){log_warn("publish suspend control: %d",r);return;}
	task*worker=task_create_kernel_ex("autosleep",suspend_worker,NULL,TASK_PRIORITY_DEFAULT,false);
	if(!worker){log_warn("create autosleep worker: %d",errno);return;}
	r=task_start(worker);
	if(r){
		log_warn("start autosleep worker: %d",r);
		task_free(worker);
		return;
	}
	uintn_t flags=spinlock_lock_irqsave(&wake_lock);
	worker_ready=true;
	suspend_changed_locked(SUSPEND_NONE);
	spinlock_unlock_irqrestore(&wake_lock,flags);
}

REGISTER_PROBE_INIT(suspend_init);
