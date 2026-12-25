/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/log.h>
#include<kernel/core/panic.h>
#include<kernel/core/reboot.h>
#include<kernel/core/irq.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/initdata.h>
#include<kernel/soc/watchdog.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/task/wait-event.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/clockevent.h>
#include<kernel/tty/serial.h>
#include<platform.h>

static spinlock watchdog_lock=spinlock_initiator;
static watchdog_device*watchdogs;
static spinlock pretimeout_lock=spinlock_initiator;
static watchdog_pretimeout*pretimeout_entries;
static bool pretimeout_busy;
static uint64_t pretimeout_requested,pretimeout_delivered;

watchdog_reboot_operation watchdog_reboot_action(kern_reboot_mode mode,bool final,unsigned flags){
	if(mode!=REBOOT_REBOOT_WARM&&mode!=REBOOT_REBOOT_COLD)return WDOG_REBOOT_STOP;
	if(final)return WDOG_REBOOT_RESTART;
	return flags&REBOOT_NOTIFY_WATCHDOG_BACKSTOP?WDOG_REBOOT_KEEP:WDOG_REBOOT_STOP;
}

static void watchdog_pretimeout_worker(work_struct*work){
	(void)work;
	uintn_t flags=spinlock_lock_irqsave(&pretimeout_lock);
	uint64_t generation=__atomic_load_n(&pretimeout_requested,__ATOMIC_ACQUIRE);
	if(generation==__atomic_load_n(&pretimeout_delivered,__ATOMIC_RELAXED)){
		spinlock_unlock_irqrestore(&pretimeout_lock,flags);
		return;
	}
	pretimeout_busy=true;
	spinlock_unlock_irqrestore(&pretimeout_lock,flags);
	for(watchdog_pretimeout*at=pretimeout_entries;at;at=at->next){
		int r=at->dump(at->data);
		if(r)log_warn("watchdog diagnostic callback %p failed: %s",(void*)at->dump,strerror(r));
	}
	flags=spinlock_lock_irqsave(&pretimeout_lock);
	__atomic_store_n(&pretimeout_delivered,generation,__ATOMIC_RELEASE);
	pretimeout_busy=false;
	spinlock_unlock_irqrestore(&pretimeout_lock,flags);
	if(generation!=__atomic_load_n(&pretimeout_requested,__ATOMIC_ACQUIRE))
		(void)queue_work(system_highpri_wq,work);
}

static DECLARE_WORK(pretimeout_work,watchdog_pretimeout_worker);

int watchdog_pretimeout_register(watchdog_pretimeout*entry){
	if(!entry||!entry->dump)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&pretimeout_lock);
	if(pretimeout_busy){spinlock_unlock_irqrestore(&pretimeout_lock,flags);return EBUSY;}
	for(watchdog_pretimeout*at=pretimeout_entries;at;at=at->next)if(at==entry){
		spinlock_unlock_irqrestore(&pretimeout_lock,flags);
		return EEXIST;
	}
	entry->next=pretimeout_entries;
	pretimeout_entries=entry;
	spinlock_unlock_irqrestore(&pretimeout_lock,flags);
	if(system_highpri_wq&&__atomic_load_n(&pretimeout_requested,__ATOMIC_ACQUIRE)!=
		__atomic_load_n(&pretimeout_delivered,__ATOMIC_ACQUIRE))
		(void)queue_work(system_highpri_wq,&pretimeout_work);
	return 0;
}

int watchdog_pretimeout_unregister(watchdog_pretimeout*entry){
	int r=ENOENT;
	if(!entry)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&pretimeout_lock);
	if(pretimeout_busy){spinlock_unlock_irqrestore(&pretimeout_lock,flags);return EBUSY;}
	for(watchdog_pretimeout**at=&pretimeout_entries;*at;at=&(*at)->next)if(*at==entry){
		*at=entry->next;
		entry->next=NULL;
		r=0;
		break;
	}
	spinlock_unlock_irqrestore(&pretimeout_lock,flags);
	return r;
}

int watchdog_pretimeout_notify(void){
	__atomic_add_fetch(&pretimeout_requested,1,__ATOMIC_RELEASE);
	if(!system_highpri_wq)return ENODEV;
	(void)queue_work(system_highpri_wq,&pretimeout_work);
	return 0;
}
// a supervisor told to stop is woken here, rather than when its next ping is due
static wait_queue watchdog_stop_wait=wait_queue_initiator("watchdog-stop");

#define WATCHDOG_SUPERVISOR_INTERVAL_MS 1000U
static bool watchdog_bark_test;
static bool watchdog_lockup_test,watchdog_lockup_started;
static unsigned watchdog_lockup_cpu,watchdog_lockup_after=60U;

REGISTER_EARLY_CMDLINE(watchdog_bark_test){
	.key="watchdog_bark_test=",
	.type=cmd_cb_bool,
	.target.boolean=&watchdog_bark_test,
	.val_len=sizeof(watchdog_bark_test),
};

REGISTER_EARLY_CMDLINE(watchdog_lockup_test){
	.key="watchdog_lockup_test=",
	.type=cmd_cb_bool,
	.target.boolean=&watchdog_lockup_test,
	.val_len=sizeof(watchdog_lockup_test),
};

REGISTER_EARLY_CMDLINE(watchdog_lockup_cpu){
	.key="watchdog_lockup_cpu=",
	.type=cmd_cb_unsigned,
	.target.ptr=&watchdog_lockup_cpu,
	.val_len=sizeof(watchdog_lockup_cpu),
	.min.uint32=0,
	.max.uint32=ARRAYLEN(cpus_virt_map)-1U,
};

REGISTER_EARLY_CMDLINE(watchdog_lockup_after){
	.key="watchdog_lockup_after=",
	.type=cmd_cb_unsigned,
	.target.ptr=&watchdog_lockup_after,
	.val_len=sizeof(watchdog_lockup_after),
	.min.uint32=1,
	.max.uint32=UINT32_MAX/1000U,
};

static int watchdog_force_lockup(void*arg){
	char line[96];
	(void)arg;
	task_msleep((uint64_t)watchdog_lockup_after*1000U);
	log_warn("watchdog forced lockup: CPU %u masking IRQs",watchdog_lockup_cpu);
	(void)irq_save();
	int length=snprintf(line,sizeof(line),"WARN: watchdog forced lockup: CPU %u IRQs masked\n",watchdog_lockup_cpu);
	if(length>0)(void)ramoops_write_atomic(line,MIN((size_t)length,sizeof(line)-1U));
	for(;;)cpu_relax();
	return 0;
}

static void watchdog_start_lockup_test(watchdog_device*wd){
	int r;
	if(!watchdog_lockup_test||
		__atomic_exchange_n(&watchdog_lockup_started,true,__ATOMIC_ACQ_REL))return;
	task*worker=task_create_kernel_ex("watchdog-lockup-test",watchdog_force_lockup,NULL,TASK_PRIORITY_DEFAULT,true);
	if(!worker){r=errno?:ENOMEM;goto fail;}
	if((r=task_bind_cpu(worker,(int)watchdog_lockup_cpu))!=0)goto free;
	/* Keep the feeder on a surviving CPU to exercise partial lockup detection. */
	for(unsigned i=0;i<ARRAYLEN(cpus_virt_map);i++){
		cpu*c=cpus_virt_map[i];
		if(i==watchdog_lockup_cpu||!c||c->status!=CPU_RUNNING)continue;
		if((r=task_bind_cpu(task_current(),(int)i))!=0)goto free;
		break;
	}
	if((r=task_start(worker))!=0)goto free;
	log_warn("watchdog lockup test: CPU %u in %u seconds; timeout %u seconds",
		watchdog_lockup_cpu,watchdog_lockup_after,wd->timeout);
	return;
free:
	task_free(worker);
fail:
	log_error("watchdog lockup test could not start: %s",strerror(r));
}

static unsigned watchdog_stalled_cpu(uint64_t*ticks){
	unsigned stalled=UINT_MAX;
	for(unsigned i=0;i<ARRAYLEN(cpus_virt_map);i++){
		cpu*c=cpus_virt_map[i];
		uint64_t now;
		if(!c||__atomic_load_n(&c->status,__ATOMIC_ACQUIRE)!=CPU_RUNNING){
			ticks[i]=UINT64_MAX;
			continue;
		}
		/*
		 * An idle CPU sleeps until the next timer deadline with a oneshot
		 * clockevent, so its tick counter legitimately stops advancing.
		 * Only a task that holds the CPU without ticking has stalled.
		 */
		if(c->task&&c->task->is_idle){
			ticks[i]=UINT64_MAX;
			continue;
		}
		if(!sched_cpu_ticks(i,&now)||!now){
			ticks[i]=UINT64_MAX;
			continue;
		}
		if(now==ticks[i]&&stalled==UINT_MAX)stalled=i;
		ticks[i]=now;
	}
	return stalled;
}

static bool supervisor_stopping(watchdog_device*wd){
	return __atomic_load_n(&wd->supervisor_stop,__ATOMIC_ACQUIRE);
}

#ifdef CONFIG_SELFTEST
int(*watchdog_test_start)(watchdog_device*wd);
#endif

/* One found counting at boot is started again, for our timeout rather than the firmware's. */
static int watchdog_take_over(watchdog_device*wd){
	int(*start)(watchdog_device*wd)=wd->ops->start;
	int r=ECANCELED;
#ifdef CONFIG_SELFTEST
	if(watchdog_test_start)start=watchdog_test_start;
#endif
	mutex_lock_uninterruptible(&wd->lock);
	if(wd->registered&&!supervisor_stopping(wd)&&!(r=start(wd)))wd->running=true;
	mutex_unlock(&wd->lock);
	return r;
}

static int watchdog_supervisor(void*arg){
	watchdog_device*wd=arg;
	uint64_t*ticks=NULL;
	unsigned missing=UINT_MAX;
	uint64_t interval=WATCHDOG_SUPERVISOR_INTERVAL_MS;
	bool taken=true;
	int r;
	if(unlikely(!wd))return EINVAL;
	if(__atomic_load_n(&wd->supervisor_stop,__ATOMIC_ACQUIRE)||
		!__atomic_load_n(&wd->registered,__ATOMIC_ACQUIRE))goto done;
	r=wd->options&WDOG_ACTIVE?watchdog_take_over(wd):watchdog_start(wd);
	if(r==EALREADY)r=0;
	if(r&&wd->options&WDOG_ACTIVE&&__atomic_load_n(&wd->registered,__ATOMIC_ACQUIRE)&&!supervisor_stopping(wd)){
		/* It counts whether or not we could start it, so it has to be fed, and more often: its timeout is unknown. */
		log_warn("watchdog %s: takeover failed: %s; feeding it until one succeeds",wd->name?:"(unnamed)",strerror(r));
		interval=MIN(interval,(uint64_t)wd->min_timeout*500U);
		taken=false,r=0;
	}
	if(r){
		if(!__atomic_load_n(&wd->registered,__ATOMIC_ACQUIRE)||
			__atomic_load_n(&wd->supervisor_stop,__ATOMIC_ACQUIRE))goto done;
		log_error(
			"watchdog %s: supervisor failed to start: %s",
			wd->name?:"(unnamed)",strerror(r)
		);
		goto done;
	}
	log_info("watchdog %s: supervisor active",wd->name?:"(unnamed)");
	if(watchdog_bark_test){
		log_warn("watchdog bark test: supervisor will not ping");
		goto done;
	}
	clockevent_device*event=clockevent_get_current();
	/* Only per-CPU periodic clockevents provide a heartbeat on every CPU. */
	if((kern_reboot_watchdog_enabled()||watchdog_lockup_test)&&event&&event->started&&event->per_cpu){
		if(!(ticks=malloc(sizeof(*ticks)*ARRAYLEN(cpus_virt_map)))){
			log_error("watchdog %s: CPU monitor allocation failed; withholding pings",wd->name);
			goto done;
		}
		for(unsigned i=0;i<ARRAYLEN(cpus_virt_map);i++)ticks[i]=UINT64_MAX;
		log_info("watchdog %s: monitoring CPU scheduler progress",wd->name);
	}
	watchdog_start_lockup_test(wd);
	/*
	 * A panic freezes only the CPU that panicked; this task could keep
	 * running elsewhere. Stopping the pings lets the watchdog reset a
	 * kernel whose panic reboot did not complete.
	 */
	while(__atomic_load_n(&wd->registered,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&wd->supervisor_stop,__ATOMIC_ACQUIRE)&&
		!kern_panic_in_progress()){
		if(kern_reboot_watchdog_expired()){
			char line[160];
			int length=snprintf(line,sizeof(line),"WARN: watchdog %s: reboot deadline reached; withholding pings\n",wd->name);
			if(length>0)(void)ramoops_write_atomic(line,MIN((size_t)length,sizeof(line)-1U));
			log_print(LOG_WARNING,line);
			break;
		}
		unsigned stalled=ticks?watchdog_stalled_cpu(ticks):UINT_MAX;
		if(stalled!=UINT_MAX){
			if(missing!=stalled){
				char task[64]="?";
				(void)sched_cpu_task_name(stalled,task,sizeof(task));
				log_warn(
					"watchdog %s: CPU %u made no scheduler progress (%s); withholding pings",
					wd->name,stalled,task
				);
			}
			missing=stalled;
		}else{
			// starting it restarts the count, so not while pings are withheld
			if(!taken&&!watchdog_take_over(wd)){
				log_info("watchdog %s: taken over",wd->name?:"(unnamed)");
				taken=true,interval=WATCHDOG_SUPERVISOR_INTERVAL_MS;
			}
			if((r=watchdog_ping(wd))!=0){
				if(__atomic_load_n(&wd->registered,__ATOMIC_ACQUIRE)&&
					!__atomic_load_n(&wd->supervisor_stop,__ATOMIC_ACQUIRE))
					log_error("watchdog %s: supervisor ping failed: %s",wd->name?:"(unnamed)",strerror(r));
				break;
			}
			missing=UINT_MAX;
		}
		// a prepared wait, frozen here for a handoff as watchdog_handoff_stop expects
		(void)wait_event_timeout(&watchdog_stop_wait,supervisor_stopping(wd),interval);
	}
done:
	free(ticks);
	__atomic_store_n(&wd->supervisor_exited,true,__ATOMIC_RELEASE);
	return 0;
}

static int watchdog_handoff_prepare(device_handoff_participant*participant,void**prepared){
	*prepared=participant->context;
	return 0;
}

static int watchdog_handoff_drain(device_handoff_participant*participant,void*prepared){
	(void)participant;
	(void)prepared;
	return 0;
}

static void watchdog_handoff_rollback(device_handoff_participant*participant,void*prepared){
	(void)participant;
	(void)prepared;
}

static void watchdog_handoff_release(device_handoff_participant*participant,void*prepared){
	(void)participant;
	(void)prepared;
}

/*
 * The next OS is handed the machine as UEFI leaves it at ExitBootServices,
 * with no watchdog counting down on a timer it does not know to ping. Every
 * task is frozen by now, the supervisor between pings, so the lock is free
 * and is not taken.
 */
static int watchdog_handoff_stop(device_handoff_participant*participant,void*prepared){
	watchdog_device*wd=prepared;
	int r;
	(void)participant;
	if(!wd||!wd->running)return 0;
	if(kern_reboot_watchdog_expired())return EBUSY;
	if(!wd->ops->stop)return ENOTSUP;
	if((r=wd->ops->stop(wd))!=0)return r;
	wd->running=false;
	__atomic_store_n(&wd->supervisor_stop,true,__ATOMIC_RELEASE);
	return 0;
}

static const device_handoff_ops watchdog_handoff_ops={
	.prepare=watchdog_handoff_prepare,
	.drain=watchdog_handoff_drain,
	.rollback=watchdog_handoff_rollback,
	.release=watchdog_handoff_release,
	.stop=watchdog_handoff_stop,
};

#ifdef CONFIG_SELFTEST
void(*watchdog_test_registered)(watchdog_device*wd);
#endif

int watchdog_register(watchdog_device*wd){
	watchdog_device*it;
	task*supervisor;
	int r;
	if(unlikely(!wd||!wd->name||!wd->name[0]||!wd->ops||!wd->ops->start||!wd->ops->ping))RET(EINVAL);
	if(!wd->min_timeout)wd->min_timeout=1;
	if(!wd->max_timeout)wd->max_timeout=UINT32_MAX;
	if(!wd->timeout)wd->timeout=wd->max_timeout;
	if(wd->timeout<wd->min_timeout||wd->timeout>wd->max_timeout)RET(EINVAL);
	supervisor=task_create_kernel_ex(
		"watchdog-supervisor",watchdog_supervisor,wd,TASK_PRIORITY_HIGHEST,false
	);
	if(unlikely(!supervisor))RET(errno?:ENOMEM);
	spinlock_lock(&watchdog_lock);
	for(it=watchdogs;it;it=it->next)if(it==wd||strcmp(it->name,wd->name)==0){
		spinlock_unlock(&watchdog_lock);
		task_free(supervisor);
		RET(EEXIST);
	}
	mutex_init(&wd->lock,"watchdog");
	wd->next=watchdogs,watchdogs=wd;
	wd->supervisor=supervisor;
	__atomic_store_n(&wd->supervisor_stop,false,__ATOMIC_RELEASE);
	__atomic_store_n(&wd->supervisor_exited,false,__ATOMIC_RELEASE);
	__atomic_store_n(&wd->registered,true,__ATOMIC_RELEASE);
	// known before the supervisor starts: nothing may write it unlocked after that
	wd->running=!!(wd->options&WDOG_ACTIVE);
	spinlock_unlock(&watchdog_lock);
	wd->handoff=(device_handoff_participant){
		.name=wd->name,
		.ops=&watchdog_handoff_ops,
		.context=wd,
		.phase=DEVICE_HANDOFF_PRODUCER,
	};
	if(!(r=device_handoff_register(&wd->handoff)))wd->handoff_registered=true;
	if(unlikely(r||(r=task_start(supervisor))!=0)){
		watchdog_device**at;
		if(wd->handoff_registered&&!device_handoff_unregister(&wd->handoff))
			wd->handoff_registered=false;
		spinlock_lock(&watchdog_lock);
		for(at=&watchdogs;*at&&*at!=wd;at=&(*at)->next);
		if(*at==wd)*at=wd->next;
		wd->next=NULL;
		__atomic_store_n(&wd->registered,false,__ATOMIC_RELEASE);
		wd->supervisor=NULL;
		spinlock_unlock(&watchdog_lock);
		// nothing would feed one already counting: stop it where the hardware can
		if(wd->running&&wd->ops->stop&&!wd->ops->stop(wd))wd->running=false;
		task_free(supervisor);
		return r;
	}
#ifdef CONFIG_SELFTEST
	if(watchdog_test_registered)watchdog_test_registered(wd);
#endif
	return 0;
}

int watchdog_unregister(watchdog_device*wd){
	watchdog_device**at;
	task*supervisor;
	int r;
	if(unlikely(!wd))RET(EINVAL);
	// never registered, its mutex never made either
	if(!__atomic_load_n(&wd->registered,__ATOMIC_ACQUIRE))RET(ENOENT);
	/* The registry sleeps, so the participant goes before the spinlock is taken. */
	if(wd->handoff_registered){
		if((r=device_handoff_unregister(&wd->handoff))!=0)return r;
		wd->handoff_registered=false;
	}
	// the mutex, which sleeps, before the spinlock, which must not be held across it
	mutex_lock_uninterruptible(&wd->lock);
	spinlock_lock(&watchdog_lock);
	for(at=&watchdogs;*at&&*at!=wd;at=&(*at)->next);
	if(!*at||wd->running){
		bool found=*at!=NULL;
		spinlock_unlock(&watchdog_lock);
		mutex_unlock(&wd->lock);
		// one still running stays a participant, as it was
		if(found&&!wd->handoff_registered&&!device_handoff_register(&wd->handoff))
			wd->handoff_registered=true;
		RET(found?EBUSY:ENOENT);
	}
	__atomic_store_n(&wd->supervisor_stop,true,__ATOMIC_RELEASE);
	__atomic_store_n(&wd->registered,false,__ATOMIC_RELEASE);
	supervisor=wd->supervisor;
	*at=wd->next,wd->next=NULL;
	spinlock_unlock(&watchdog_lock);
	mutex_unlock(&wd->lock);
	if(supervisor){
		if(sched_is_enabled()){
			// out of its wait between pings at once, and joined once it is out
			(void)wait_queue_wake_all(&watchdog_stop_wait);
			(void)task_join(supervisor,NULL);
		}else{
			(void)task_detach(supervisor);
		}
		wd->supervisor=NULL;
	}
	return 0;
}

watchdog_device*watchdog_get(const char*name){
	watchdog_device*wd;
	if(unlikely(!name))return NULL;
	spinlock_lock(&watchdog_lock);
	for(wd=watchdogs;wd&&strcmp(wd->name,name);wd=wd->next);
	spinlock_unlock(&watchdog_lock);
	return wd;
}

int watchdog_start(watchdog_device*wd){
	int r;
	if(unlikely(!wd||!wd->ops))RET(EINVAL);
	mutex_lock_uninterruptible(&wd->lock);
	if(unlikely(!wd->registered)){
		mutex_unlock(&wd->lock);
		RET(EINVAL);
	}
	if(wd->running){
		mutex_unlock(&wd->lock);
		RET(EALREADY);
	}
	r=wd->ops->start(wd);
	if(!r)wd->running=true;
	mutex_unlock(&wd->lock);
	return r;
}

int watchdog_stop(watchdog_device*wd){
	int r;
	if(unlikely(!wd||!wd->ops))RET(EINVAL);
	if(kern_reboot_watchdog_expired())RET(EBUSY);
	mutex_lock_uninterruptible(&wd->lock);
	if(wd->running&&kern_reboot_watchdog_expired()){
		mutex_unlock(&wd->lock);
		RET(EBUSY);
	}
	if(unlikely(!wd->registered)){
		mutex_unlock(&wd->lock);
		RET(EINVAL);
	}
	if(!wd->running){
		__atomic_store_n(&wd->supervisor_stop,true,__ATOMIC_RELEASE);
		mutex_unlock(&wd->lock);
		return 0;
	}
	if(wd->options&WDOG_NO_WAY_OUT){
		mutex_unlock(&wd->lock);
		RET(EBUSY);
	}
	if(wd->ops->stop)r=wd->ops->stop(wd);
	else r=ENOTSUP;
	if(!r){
		wd->running=false;
		__atomic_store_n(&wd->supervisor_stop,true,__ATOMIC_RELEASE);
	}
	mutex_unlock(&wd->lock);
	return r;
}

int watchdog_ping(watchdog_device*wd){
	int r;
	if(unlikely(!wd||!wd->ops||!wd->ops->ping))RET(EINVAL);
	if(kern_reboot_watchdog_expired())RET(ETIMEDOUT);
	mutex_lock_uninterruptible(&wd->lock);
	if(kern_reboot_watchdog_expired()){
		mutex_unlock(&wd->lock);
		RET(ETIMEDOUT);
	}
	if(unlikely(!wd->registered)){
		mutex_unlock(&wd->lock);
		RET(EINVAL);
	}
	r=wd->ops->ping(wd);
	mutex_unlock(&wd->lock);
	return r;
}

int watchdog_set_timeout(watchdog_device*wd,uint32_t seconds){
	int r;
	if(unlikely(!wd||!wd->registered||!wd->ops||!seconds||seconds<wd->min_timeout||seconds>wd->max_timeout))RET(EINVAL);
	mutex_lock_uninterruptible(&wd->lock);
	if(wd->running&&kern_reboot_watchdog_expired()){
		mutex_unlock(&wd->lock);
		RET(EBUSY);
	}
	if(!wd->ops->set_timeout)r=ENOTSUP;
	else r=wd->ops->set_timeout(wd,seconds);
	if(!r)wd->timeout=seconds;
	mutex_unlock(&wd->lock);
	return r;
}

int watchdog_get_timeleft(watchdog_device*wd,uint32_t*seconds){
	int r;
	if(unlikely(!wd||!seconds||!wd->registered||!wd->ops))RET(EINVAL);
	mutex_lock_uninterruptible(&wd->lock);
	if(wd->ops->get_timeleft)r=wd->ops->get_timeleft(wd,seconds);
	else{
		*seconds=wd->timeout;
		r=0;
	}
	mutex_unlock(&wd->lock);
	return r;
}
