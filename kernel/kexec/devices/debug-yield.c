/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "debug-yield"
#include"device-handoff-private.h"
#include<kernel/core/log.h>

static mutex yield_lock=mutex_initiator("device-debug-yield");
static device_debug_yield*yield_hooks;
static unsigned yield_users;

int device_debug_yield_register(device_debug_yield*hook){
	device_debug_yield**at;
	if(!hook||!hook->name||!hook->yield||!hook->restore)return EINVAL;
	mutex_lock_uninterruptible(&yield_lock);
	if(hook->registered){
		mutex_unlock(&yield_lock);
		return EEXIST;
	}
	for(at=&yield_hooks;*at;at=&(*at)->next);
	hook->next=NULL,hook->yielded=false;
	*at=hook;
	hook->registered=true;
	mutex_unlock(&yield_lock);
	return 0;
}

int device_debug_yield_unregister(device_debug_yield*hook){
	device_debug_yield**at;
	int error=ENOENT;
	if(!hook)return EINVAL;
	mutex_lock_uninterruptible(&yield_lock);
	if(hook->yielded)error=EBUSY;
	else for(at=&yield_hooks;*at;at=&(*at)->next)if(*at==hook){
		*at=hook->next;
		hook->next=NULL,hook->registered=false;
		error=0;
		break;
	}
	mutex_unlock(&yield_lock);
	return error;
}

size_t device_debug_yield_begin(void){
	size_t count=0;
	mutex_lock_uninterruptible(&yield_lock);
	for(device_debug_yield*hook=yield_hooks;hook;hook=hook->next){
		int error;
		/* A later image may bring a newly registered controller into an
		 * already active yield interval. */
		if(hook->yielded)continue;
		if((error=hook->yield(hook))){
			log_warn("boot debugger yield of %s failed: %s",hook->name,strerror(error));
			continue;
		}
		hook->yielded=true;
		log_info("boot debugger: %s yielded to the EFI image",hook->name);
	}
	for(device_debug_yield*hook=yield_hooks;hook;hook=hook->next)
		if(hook->yielded)count++;
	if(count)yield_users++;
	mutex_unlock(&yield_lock);
	return count;
}

size_t device_debug_yield_mmio(device_debug_mmio*windows,size_t max){
	size_t count=0;
	if(!windows||!max)return 0;
	mutex_lock_uninterruptible(&yield_lock);
	for(device_debug_yield*hook=yield_hooks;hook&&count<max;hook=hook->next)
		if(hook->yielded&&hook->mmio)count+=hook->mmio(hook,windows+count,max-count);
	mutex_unlock(&yield_lock);
	return count;
}

static void restore_from(device_debug_yield*hook){
	if(!hook)return;
	restore_from(hook->next);
	if(!hook->yielded)return;
	hook->restore(hook);
	hook->yielded=false;
	log_info("boot debugger: %s taken back",hook->name);
}

void device_debug_yield_end(void){
	mutex_lock_uninterruptible(&yield_lock);
	if(yield_users&&!--yield_users)restore_from(yield_hooks);
	mutex_unlock(&yield_lock);
}
