/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<string.h>
#include<kernel/watchdog.h>

static spinlock watchdog_lock=spinlock_initiator;
static watchdog_device*watchdogs;

int watchdog_register(watchdog_device*wd){
	watchdog_device*it;
	if(unlikely(!wd||!wd->name||!wd->name[0]||!wd->ops||
		!wd->ops->start||!wd->ops->ping))RET(EINVAL);
	if(!wd->min_timeout)wd->min_timeout=1;
	if(!wd->max_timeout)wd->max_timeout=UINT32_MAX;
	if(!wd->timeout)wd->timeout=wd->max_timeout;
	if(wd->timeout<wd->min_timeout||wd->timeout>wd->max_timeout)RET(EINVAL);
	spinlock_lock(&watchdog_lock);
	for(it=watchdogs;it;it=it->next)if(it==wd||strcmp(it->name,wd->name)==0){
		spinlock_unlock(&watchdog_lock);RET(EEXIST);
	}
	mutex_init(&wd->lock,"watchdog");
	wd->next=watchdogs,watchdogs=wd,wd->registered=true,wd->running=false;
	spinlock_unlock(&watchdog_lock);
	return 0;
}

int watchdog_unregister(watchdog_device*wd){
	watchdog_device**at;
	if(unlikely(!wd))RET(EINVAL);
	spinlock_lock(&watchdog_lock);
	for(at=&watchdogs;*at&&*at!=wd;at=&(*at)->next);
	if(!*at){spinlock_unlock(&watchdog_lock);RET(ENOENT);}
	if(wd->running){spinlock_unlock(&watchdog_lock);RET(EBUSY);}
	*at=wd->next,wd->next=NULL,wd->registered=false;
	spinlock_unlock(&watchdog_lock);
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
	if(unlikely(!wd||!wd->registered||!wd->ops))RET(EINVAL);
	mutex_lock(&wd->lock);
	if(wd->running){mutex_unlock(&wd->lock);RET(EALREADY);}
	r=wd->ops->start(wd);
	if(!r)wd->running=true;
	mutex_unlock(&wd->lock);
	return r;
}

int watchdog_stop(watchdog_device*wd){
	int r;
	if(unlikely(!wd||!wd->registered||!wd->ops))RET(EINVAL);
	mutex_lock(&wd->lock);
	if(!wd->running){mutex_unlock(&wd->lock);return 0;}
	if(wd->options&WDOG_NO_WAY_OUT){mutex_unlock(&wd->lock);RET(EBUSY);}
	r=wd->ops->stop?wd->ops->stop(wd):ENOTSUP;
	if(!r)wd->running=false;
	mutex_unlock(&wd->lock);
	return r;
}

int watchdog_ping(watchdog_device*wd){
	int r;
	if(unlikely(!wd||!wd->registered||!wd->ops||!wd->ops->ping))RET(EINVAL);
	mutex_lock(&wd->lock);
	r=wd->ops->ping(wd);
	mutex_unlock(&wd->lock);
	return r;
}

int watchdog_set_timeout(watchdog_device*wd,uint32_t seconds){
	int r;
	if(unlikely(!wd||!wd->registered||!wd->ops||!seconds||
		seconds<wd->min_timeout||seconds>wd->max_timeout))RET(EINVAL);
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
	else{*seconds=wd->timeout;r=0;}
	mutex_unlock(&wd->lock);
	return r;
}
