/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel reboot and power-off
 *
 */

#define TAG "reboot"
#include<errno.h>
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdlib.h>
#include<stdbool.h>
#include<stddef.h>
#include<limits.h>
#include<string.h>
#include<stdio.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/reboot.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/core/device-pm.h>
#include<kernel/core/panic.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/initdata.h>
#include<kernel/fs/filesystem.h>
#include<kernel/security/security.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/power/suspend.h>
#include<kernel/time/timer.h>
#include<kernel/tty/serial.h>
#include<platform.h>

struct reboot_notifier{
	uint64_t priority;
	kern_reboot_notify func;
	void*data;
};

static list_ext*reboot_notify=NULL;
static spinlock reboot_lock=spinlock_initiator;
static uint64_t reboot_exec=0;
static unsigned reboot_timeout;
static bool reboot_stall_test;
static bool reboot_no_action_test;
/* Selftests: the notifier registry answers as it does once a reboot has begun. */
static bool reboot_notify_test_frozen;
static int reboot_suspend_error;

void kern_reboot_suspend_result(int error){
	if(error)__atomic_store_n(&reboot_suspend_error,error,__ATOMIC_RELEASE);
}
static bool reboot_busy_test;

int kern_reboot_sync_filesystems(void){
	return filesystem_sync_all();
}

REGISTER_EARLY_CMDLINE(reboot_no_action_test){
	.key="reboot_no_action_test",
	.type=cmd_cb_bool,
	.target.boolean=&reboot_no_action_test,
	.val_len=sizeof(reboot_no_action_test),
};

REGISTER_EARLY_CMDLINE(reboot_busy_test){
	.key="reboot_busy_test",
	.type=cmd_cb_bool,
	.target.boolean=&reboot_busy_test,
	.val_len=sizeof(reboot_busy_test),
};

enum reboot_phase{
	REBOOT_PREPARING=1,
	REBOOT_ACTION,
	REBOOT_FINAL,
};

unsigned kern_reboot_watchdog_flags(kern_reboot_mode mode,bool expired,bool panicking){
	if(mode!=REBOOT_REBOOT_WARM&&mode!=REBOOT_REBOOT_COLD)return 0;
	return expired||panicking?REBOOT_NOTIFY_WATCHDOG_BACKSTOP:0;
}

bool kern_reboot_watchdog_enabled(void){
	return reboot_timeout!=0;
}

bool kern_reboot_watchdog_expired(void){
	uint64_t state=__atomic_load_n(&reboot_exec,__ATOMIC_ACQUIRE);
	if(state)return !!(state&REBOOT_NOTIFY_WATCHDOG_BACKSTOP);
	return reboot_timeout&&timer_read_milliseconds()>=(uint64_t)reboot_timeout*1000U;
}

static void reboot_trace(const char*phase,uint64_t priority,kern_reboot_notify func){
	char line[192];
	int length=snprintf(line,sizeof(line),"reboot: %s priority %#"FMT_H64" callback %p\n",
		phase,priority,(void*)func);
	if(length>0)(void)ramoops_write_atomic(line,MIN((size_t)length,sizeof(line)-1U));
	if(!kern_panic_in_progress())log_print(LOG_DEBUG,line);
}

static void reboot_stall(kern_reboot_notify_data*data){
	(void)data;
	reboot_trace("test notifier stalled; watchdog must reset",0,NULL);
	for(;;){
		task_msleep(5000);
		reboot_trace("test notifier still scheduled",0,NULL);
	}
}

/*
 * The pre-action notifiers have run, so returning to the caller would leave
 * it in a half-shut-down system. Reset through firmware if no action
 * notifier did it, otherwise stay frozen.
 */
static noreturn void reboot_firmware_reset(const char*reason){
	log_emerg("%s, requesting an architecture reset",reason);
	log_flush_all();
	if(arch_reset_fallback_supported()&&arch_reset_fallback())
		log_emerg("architecture reset returned");
	else log_emerg("no architecture reset available");
	log_flush_all();
	kernel_running=false;
	cpu_freeze();
}

static noreturn void reboot_freeze_without_action(void){
	reboot_trace("no action notifier available",0,NULL);
	reboot_firmware_reset("no reboot handler ran");
}

static void reboot_busy_test_panic(void){
	if(!reboot_busy_test)return;
	reboot_lock.val=1;
	log_info("reboot: holding notifier registry for the panic test");
	panic("deliberate notifier busy panic test");
}

static int reboot_request(kern_reboot_mode mode, const void *arg, size_t len,
			  const char *fallback)
{
	list_ext*l,*f;
	uint64_t cp,np=0;
	uint64_t expected=0;
	bool panicking=kern_panic_in_progress();
	bool inhibited=!panicking;
	bool action=false;
	if(unlikely((arg==NULL)==(len>0)))RET(EINVAL);
	if(mode!=REBOOT_REBOOT_COLD&&mode!=REBOOT_REBOOT_WARM&&
		mode!=REBOOT_POWER_OFF&&mode!=REBOOT_HALT&&mode!=REBOOT_SUSPEND)
		RET(ENOTSUP);
	unsigned flags=kern_reboot_watchdog_flags(mode,kern_reboot_watchdog_expired(),panicking);
	kern_reboot_notify_data d = {
		.mode = mode,
		.arg = arg,
		.len = len,
		.fallback = fallback,
		.flags = flags,
	};
	uint64_t state=((uint64_t)REBOOT_PREPARING<<32)|flags;
	if(!__atomic_compare_exchange_n(&reboot_exec,&expected,state,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))RET(EBUSY);
	if(mode==REBOOT_SUSPEND)__atomic_store_n(&reboot_suspend_error,0,__ATOMIC_RELEASE);
	if(inhibited&&suspend_inhibit_transition()){
		char id[64]="";
		bool running=device_pm_current(id,sizeof(id));
		/* A suspend request returns: it must not overlap a running device phase. */
		if(mode==REBOOT_SUSPEND){
			suspend_allow();
			__atomic_store_n(&reboot_exec,0,__ATOMIC_RELEASE);
			RET(EBUSY);
		}
		log_err("pm: %s callback still running, rebooting anyway",running?id:"suspend cycle");
	}
	reboot_trace(mode==REBOOT_REBOOT_WARM?"warm reset begin":
		mode==REBOOT_REBOOT_COLD?"cold reset begin":
		mode==REBOOT_SUSPEND?"suspend begin":"shutdown begin",0,NULL);
	if(!panicking){
		switch(mode){
			case REBOOT_REBOOT_COLD:
			case REBOOT_REBOOT_WARM:
				if(len)log_alert("Rebooting with '%.*s'...",(int)MIN(len,(size_t)INT_MAX),(const char*)arg);
				else log_alert("Rebooting...");
			break;
			case REBOOT_POWER_OFF:
				log_alert("Powering off...");
			break;
			case REBOOT_HALT:
				log_alert("System halted");
			break;
				case REBOOT_SUSPEND:
					log_debug("Suspending...");
				break;
			default:
				if(inhibited)suspend_allow();
				RET(ENOTSUP);
		}
		if(mode!=REBOOT_SUSPEND)security_audit_drain(SECURITY_AUDIT_DRAIN_MS);
		reboot_trace("console flush begin",0,NULL);
		log_flush_sync();
		serial_drain_all();
		reboot_trace("console flush returned",0,NULL);
		reboot_trace("filesystem sync begin",0,NULL);
		int sync_error=kern_reboot_sync_filesystems();
		if(sync_error){
			log_warn("reboot: filesystem sync failed; continuing: %s",
				strerror(sync_error));
		}
		reboot_trace("filesystem sync returned",0,NULL);
	}
	/* Registration freezes at reboot_exec; callbacks can sleep without this lock. */
	if(panicking){
		if(spinlock_trylock(&reboot_lock)!=0){
			reboot_trace("notifier registry busy; requesting an architecture reset",0,NULL);
			reboot_firmware_reset("reboot notifier registry busy");
		}
	}else spinlock_lock(&reboot_lock);
	f=list_first_ext(reboot_notify);
	spinlock_unlock(&reboot_lock);
	if(f)do{
		cp=np,l=f;
		do{
			LIST_DATA_DECLARE(n,l,struct reboot_notifier*);
			if(unlikely(!n||!n->func))continue;
			if(n->priority>=REBOOT_PRIO_ACTION&&!reboot_no_action_test)
				action=true;
			if(n->priority>cp&&(np==cp||np>n->priority))
				np=n->priority;
			if(n->priority!=cp)continue;
			if(reboot_no_action_test&&cp>=REBOOT_PRIO_ACTION)continue;
			if(cp>=REBOOT_PRIO_ACTION)
				__atomic_store_n(&reboot_exec,((uint64_t)REBOOT_ACTION<<32)|flags,__ATOMIC_RELEASE);
			d.priority=n->priority,d.data=n->data;
			reboot_trace("notifier begin",cp,n->func);
			n->func(&d);
			reboot_trace("notifier returned",cp,n->func);
		}while((l=list_next_ext(l)));
	}while(np!=cp);
	__atomic_store_n(&reboot_exec,((uint64_t)REBOOT_FINAL<<32)|flags,__ATOMIC_RELEASE);
	reboot_trace("final action returned",0,NULL);
	if(!action){
		if(mode==REBOOT_SUSPEND){
			__atomic_store_n(&reboot_exec,0,__ATOMIC_RELEASE);
			if(inhibited)suspend_allow();
			RET(ENOTSUP);
		}
		reboot_freeze_without_action();
	}
	if(mode==REBOOT_SUSPEND){
		int suspend_error=__atomic_load_n(&reboot_suspend_error,__ATOMIC_ACQUIRE);
		/* PSCI returns here after wake; keep the running system alive. */
		__atomic_store_n(&reboot_exec,0,__ATOMIC_RELEASE);
		if(inhibited)suspend_allow();
		RET(suspend_error);
	}
	kernel_running=false;
	cpu_freeze();
	RET(0);
}

int kern_restart_with_fallback(const char *reason, const char *fallback)
{
	if (!reason || !fallback)
		return EINVAL;
	return reboot_request(REBOOT_REBOOT_WARM, reason, strlen(reason), fallback);
}

int kern_reboot_with(kern_reboot_mode mode, const void *arg, size_t len)
{
	return reboot_request(mode, arg, len, NULL);
}

int kern_reboot(kern_reboot_mode mode){
	return kern_reboot_with(mode,NULL,0);
}

static bool notifier_cmp(list*l,void*d){
	struct reboot_notifier*n1=d;
	LIST_DATA_DECLARE(n2,l,struct reboot_notifier*);
	return n1&&n2&&memcmp(n1,n2,sizeof(struct reboot_notifier))==0;
}

int kern_reboot_notify_register(uint64_t priority,kern_reboot_notify func,void*data){
	int ret;
	struct reboot_notifier notifier;
	if(unlikely(!func))RET(EINVAL);
	if(__atomic_load_n(&reboot_exec,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&reboot_notify_test_frozen,__ATOMIC_ACQUIRE))RET(EBUSY);
	notifier.priority=priority;
	notifier.func=func,notifier.data=data;
	spinlock_lock(&reboot_lock);
	if(__atomic_load_n(&reboot_exec,__ATOMIC_ACQUIRE)){
		spinlock_unlock(&reboot_lock);
		RET(EBUSY);
	}
	if(likely(!list_search_one(
		(list*)reboot_notify,
		notifier_cmp,
		&notifier
	))){
		ret=list_obj_add_new_dup(
			&reboot_notify,
			&notifier,
			sizeof(notifier)
		);
		if(unlikely(ret==0&&errno!=0))ret=errno;
	}else ret=EEXIST;
	spinlock_unlock(&reboot_lock);
	RET(ret);
}

int kern_reboot_notify_unregister(uint64_t priority,kern_reboot_notify func,void*data){
	int ret;
	list_ext*l;
	struct reboot_notifier notifier;
	if(unlikely(!func))RET(EINVAL);
	if(__atomic_load_n(&reboot_exec,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&reboot_notify_test_frozen,__ATOMIC_ACQUIRE))RET(EBUSY);
	notifier.priority=priority;
	notifier.func=func,notifier.data=data;
	spinlock_lock(&reboot_lock);
	if(__atomic_load_n(&reboot_exec,__ATOMIC_ACQUIRE)){
		spinlock_unlock(&reboot_lock);
		RET(EBUSY);
	}
	l=(list_ext*)list_search_one(
		(list*)reboot_notify,
		notifier_cmp,
		&notifier
	);
	if(likely(l)){
		ret=list_obj_del(
			(list**)&reboot_notify,
			(list*)l,list_default_free
		);
		if(unlikely(ret==0&&errno!=0))ret=errno;
	}else ret=ENOENT;
	spinlock_unlock(&reboot_lock);
	RET(ret);
}

static char reboot_timeout_reason[CMDLINE_VALUE_MAX];
static spinlock reboot_timeout_lock=spinlock_initiator;
static wait_queue reboot_timeout_wait=wait_queue_initiator("reboot-timeout");

unsigned long long kern_reboot_timeout_remaining_ms(void){
	uint64_t deadline=(uint64_t)__atomic_load_n(&reboot_timeout,__ATOMIC_ACQUIRE)*1000U;
	uint64_t now=timer_read_milliseconds();
	return deadline>now?deadline-now:0;
}

int kern_reboot_timeout_cancel(void){
	uint64_t now,deadline;
	uintn_t flags=spinlock_lock_irqsave(&reboot_timeout_lock);
	deadline=(uint64_t)reboot_timeout*1000U;
	now=timer_read_milliseconds();
	if(!deadline||now>=deadline){
		spinlock_unlock_irqrestore(&reboot_timeout_lock,flags);
		return deadline?ETIMEDOUT:ENOENT;
	}
	__atomic_store_n(&reboot_timeout,0U,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&reboot_timeout_lock,flags);
	(void)wait_queue_wake_all(&reboot_timeout_wait);
	wake_irq_reevaluate();
	log_info("boot deadline cancelled with %llu ms left",
		(unsigned long long)(deadline-now));
	return 0;
}

int kern_reboot_timeout_set(unsigned seconds){
	uint64_t now,deadline;
	uintn_t flags=spinlock_lock_irqsave(&reboot_timeout_lock);
	deadline=(uint64_t)reboot_timeout*1000U;
	now=timer_read_milliseconds();
	if(!deadline||now>=deadline||(uint64_t)seconds*1000U<=now){
		spinlock_unlock_irqrestore(&reboot_timeout_lock,flags);
		return !deadline?ENOENT:now>=deadline?ETIMEDOUT:EINVAL;
	}
	__atomic_store_n(&reboot_timeout,seconds,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&reboot_timeout_lock,flags);
	(void)wait_queue_wake_all(&reboot_timeout_wait);
	log_info("boot deadline moved to %u seconds after boot",seconds);
	return 0;
}

void kern_reboot_notify_test_freeze(bool frozen){
	__atomic_store_n(&reboot_notify_test_frozen,frozen,__ATOMIC_RELEASE);
}

void kern_reboot_notify_test_no_action(bool no_action){
	reboot_no_action_test=no_action;
}

int kern_reboot_timeout_test_arm(unsigned seconds){
	uintn_t flags=spinlock_lock_irqsave(&reboot_timeout_lock);
	if(reboot_timeout){
		spinlock_unlock_irqrestore(&reboot_timeout_lock,flags);
		return EBUSY;
	}
	__atomic_store_n(&reboot_timeout,seconds,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&reboot_timeout_lock,flags);
	wake_irq_reevaluate();
	return 0;
}

static int reboot_timeout_worker(void*data){
	uint64_t now,deadline;
	size_t length=strnlen(reboot_timeout_reason,sizeof(reboot_timeout_reason));
	uintn_t flags;
	(void)data;
	flags=spinlock_lock_irqsave(&reboot_timeout_lock);
	/* Read again on every wake: the deadline can be moved or cancelled. */
	while(reboot_timeout&&(now=timer_read_milliseconds())<(deadline=(uint64_t)reboot_timeout*1000U))
		(void)sched_handoff_wait(&reboot_timeout_wait,&reboot_timeout_lock,&flags,deadline-now);
	bool cancelled=!reboot_timeout;
	spinlock_unlock_irqrestore(&reboot_timeout_lock,flags);
	if(cancelled)return 0;
	reboot_trace("boot deadline expired; watchdog pings blocked",0,NULL);
	log_notice("reboot: %u seconds since boot elapsed",reboot_timeout);
	if(length)(void)kern_reboot_with(REBOOT_REBOOT_WARM,reboot_timeout_reason,length);
	else (void)kern_reboot(REBOOT_REBOOT_WARM);
	return 0;
}

static void reboot_timeout_start(void){
	task*worker;
	int r;
	reboot_busy_test_panic();
	if(reboot_stall_test&&(r=kern_reboot_notify_register(REBOOT_PRIO_PRE+1U,reboot_stall,NULL))!=0)
		log_err("reboot: cannot register stalled notifier test: %s",strerror(r));
	if(!reboot_timeout)return;
	worker=task_create_kernel_ex("reboot-timeout",reboot_timeout_worker,NULL,TASK_PRIORITY_DEFAULT,false);
	if(unlikely(!worker)){
		log_err("reboot: cannot create timeout task: %s",strerror(errno?:ENOMEM));
		return;
	}
	if((r=task_start(worker))!=0){
		task_free(worker);
		log_err("reboot: cannot start timeout task: %s",strerror(r));
		return;
	}
	log_info("reboot: rebooting %u seconds after boot",reboot_timeout);
}

REGISTER_TASK_INIT(reboot_timeout_start);
REGISTER_EARLY_CMDLINE(reboot_stall_test){
	.key="reboot_stall_test=",
	.type=cmd_cb_bool,
	.target.boolean=&reboot_stall_test,
	.val_len=sizeof(reboot_stall_test),
};
REGISTER_EARLY_CMDLINE(reboot_timeout){
	.key="reboot_timeout=",
	.type=cmd_cb_unsigned,
	.target.ptr=&reboot_timeout,
	.val_len=sizeof(reboot_timeout),
	.min.uint32=0,
	.max.uint32=UINT32_MAX/1000U,
};
REGISTER_EARLY_CMDLINE(reboot_timeout_reason){
	.key="reboot_timeout_reason=",
	.type=cmd_cb_str,
	.target.ptr=reboot_timeout_reason,
	.val_len=sizeof(reboot_timeout_reason),
};
