/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/panic.h>
#include<kernel/soc/watchdog.h>
#include<kernel/task/task-api.h>

static spinlock watchdog_lock=spinlock_initiator;
static watchdog_device*watchdogs;

#define WATCHDOG_SUPERVISOR_INTERVAL_MS 1000U

static int watchdog_supervisor(void*arg){
	watchdog_device*wd=arg;
	int r;
	if(unlikely(!wd))return EINVAL;
	if(__atomic_load_n(&wd->supervisor_stop,__ATOMIC_ACQUIRE)||
		!__atomic_load_n(&wd->registered,__ATOMIC_ACQUIRE))goto done;
	r=watchdog_start(wd);
	if(r==EALREADY)r=0;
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
	/*
	 * A panic freezes only the CPU that panicked; this task could keep
	 * running elsewhere. Stopping the pings lets the watchdog reset a
	 * kernel whose panic reboot did not complete.
	 */
	while(__atomic_load_n(&wd->registered,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&wd->supervisor_stop,__ATOMIC_ACQUIRE)&&
		!kern_panic_in_progress()){
		if((r=watchdog_ping(wd))!=0){
			if(__atomic_load_n(&wd->registered,__ATOMIC_ACQUIRE)&&
				!__atomic_load_n(&wd->supervisor_stop,__ATOMIC_ACQUIRE))
				log_error("watchdog %s: supervisor ping failed: %s",wd->name?:"(unnamed)",strerror(r));
			break;
		}
		task_msleep(WATCHDOG_SUPERVISOR_INTERVAL_MS);
	}
done:
	__atomic_store_n(&wd->supervisor_exited,true,__ATOMIC_RELEASE);
	return 0;
}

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
	__atomic_store_n(&wd->registered,true,__ATOMIC_RELEASE),wd->running=false;
	spinlock_unlock(&watchdog_lock);
	if(unlikely((r=task_start(supervisor))!=0)){
		watchdog_device**at;
		spinlock_lock(&watchdog_lock);
		for(at=&watchdogs;*at&&*at!=wd;at=&(*at)->next);
		if(*at==wd)*at=wd->next;
		wd->next=NULL;
		__atomic_store_n(&wd->registered,false,__ATOMIC_RELEASE);
		wd->supervisor=NULL;
		spinlock_unlock(&watchdog_lock);
		task_free(supervisor);
		return r;
	}
	return 0;
}

int watchdog_unregister(watchdog_device*wd){
	watchdog_device**at;
	task*supervisor;
	if(unlikely(!wd))RET(EINVAL);
	spinlock_lock(&watchdog_lock);
	for(at=&watchdogs;*at&&*at!=wd;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&watchdog_lock);
		RET(ENOENT);
	}
	mutex_lock(&wd->lock);
	if(wd->running){
		mutex_unlock(&wd->lock);
		spinlock_unlock(&watchdog_lock);
		RET(EBUSY);
	}
	__atomic_store_n(&wd->supervisor_stop,true,__ATOMIC_RELEASE);
	__atomic_store_n(&wd->registered,false,__ATOMIC_RELEASE);
	supervisor=wd->supervisor;
	*at=wd->next,wd->next=NULL;
	mutex_unlock(&wd->lock);
	spinlock_unlock(&watchdog_lock);
	if(supervisor){
		if(sched_is_enabled()){
			while(!__atomic_load_n(&wd->supervisor_exited,__ATOMIC_ACQUIRE))task_msleep(1);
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
	mutex_lock(&wd->lock);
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
	mutex_lock(&wd->lock);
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
	mutex_lock(&wd->lock);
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
	mutex_lock(&wd->lock);
	if(!wd->ops->set_timeout)r=ENOTSUP;
	else r=wd->ops->set_timeout(wd,seconds);
	if(!r)wd->timeout=seconds;
	mutex_unlock(&wd->lock);
	return r;
}

int watchdog_get_timeleft(watchdog_device*wd,uint32_t*seconds){
	int r;
	if(unlikely(!wd||!seconds||!wd->registered||!wd->ops))RET(EINVAL);
	mutex_lock(&wd->lock);
	if(wd->ops->get_timeleft)r=wd->ops->get_timeleft(wd,seconds);
	else{
		*seconds=wd->timeout;
		r=0;
	}
	mutex_unlock(&wd->lock);
	return r;
}
