/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "device-handoff"
#include"device-handoff-private.h"
#include<kernel/core/log.h>

/* Held while hooks run, so they may sleep; a hook must not register or unregister one. */
static mutex offline_lock=mutex_initiator("device-handoff-offline");
static device_handoff_offline*offline_hooks;

int device_handoff_offline_register(device_handoff_offline*hook){
	device_handoff_offline**at;
	if(!hook||!hook->name||!hook->offline||!hook->online)return EINVAL;
	mutex_lock_uninterruptible(&offline_lock);
	if(hook->registered){
		mutex_unlock(&offline_lock);
		return EEXIST;
	}
	for(at=&offline_hooks;*at&&!(hook->consumer&&!(*at)->consumer);at=&(*at)->next);
	hook->next=*at,hook->offlined=false;
	*at=hook;
	hook->registered=true;
	mutex_unlock(&offline_lock);
	return 0;
}

int device_handoff_offline_unregister(device_handoff_offline*hook){
	device_handoff_offline**at;
	int error=ENOENT;
	if(!hook)return EINVAL;
	mutex_lock_uninterruptible(&offline_lock);
	if(hook->offlined)error=EBUSY;
	else for(at=&offline_hooks;*at;at=&(*at)->next)if(*at==hook){
		*at=hook->next;
		hook->next=NULL,hook->registered=false;
		error=0;
		break;
	}
	mutex_unlock(&offline_lock);
	return error;
}

static void bring_online(device_handoff_offline*hook){
	int error;
	if(!hook)return;
	bring_online(hook->next);
	if(!hook->offlined)return;
	if((error=hook->online(hook)))log_warn("device handoff %s online failed: %s",hook->name,strerror(error));
	hook->offlined=false;
}

void device_handoff_bring_online(void){
	mutex_lock_uninterruptible(&offline_lock);
	bring_online(offline_hooks);
	mutex_unlock(&offline_lock);
}

int device_handoff_take_offline(void){
	int error=0;
	mutex_lock_uninterruptible(&offline_lock);
	for(device_handoff_offline*hook=offline_hooks;hook;hook=hook->next){
		if(hook->offlined)continue;
		if((error=hook->offline(hook))){
			log_warn("device handoff %s offline failed: %s",hook->name,strerror(error));
			/* The callback may have stopped hardware before reporting cleanup failure. */
			hook->offlined=true;
			break;
		}
		hook->offlined=true;
	}
	if(error)bring_online(offline_hooks);
	mutex_unlock(&offline_lock);
	return error;
}
