/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Dynamic window output registry and referenced routing lookups.
 */

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include"device-private.h"

#define WINDOW_DEVICE_INITIAL_CAPACITY 32U
#define WINDOW_DEVICE_RESERVED ((window_device*)(uintptr_t)1)

static spinlock window_device_registry_lock=spinlock_initiator;
static window_device**window_devices;
static size_t window_device_capacity;

static window_device*window_device_get_locked(unsigned index);

static window_device*window_device_get_live_locked(unsigned index){
	window_device*windowdev=index<window_device_capacity?window_devices[index]:NULL;
	if(!windowdev||windowdev==WINDOW_DEVICE_RESERVED||!windowdev->registered||
		windowdev->unregistering)return NULL;
	__atomic_add_fetch(&windowdev->input_users,1U,__ATOMIC_ACQUIRE);
	return windowdev;
}

static bool window_device_identity_valid(window_device*windowdev){
	display_device*display;
	display_record record={0};
	if(!windowdev||!windowdev->display)return false;
	display=windowdev->display->data;
	return display&&display->endpoint&&
		!display_endpoint_record_get(display->endpoint,&record)&&record.connected&&
		record.id==windowdev->endpoint_id&&record.attachment==windowdev->attachment_id&&
		record.output_generation==windowdev->output_generation;
}

window_device*window_device_find(device*display){
	window_device*result=NULL;
	uintn_t flags=spinlock_lock_irqsave(&window_device_registry_lock);
	for(size_t index=0;index<window_device_capacity;index++)if(
		window_devices[index]&&window_devices[index]!=WINDOW_DEVICE_RESERVED&&
		window_devices[index]->display==display
	){
		result=window_devices[index];
		break;
	}
	spinlock_unlock_irqrestore(&window_device_registry_lock,flags);
	return result;
}

window_device*window_device_acquire_display(device*display){
	window_device*windowdev=NULL;
	uintn_t flags=spinlock_lock_irqsave(&window_device_registry_lock);
	for(size_t index=0;index<window_device_capacity;index++){
		window_device*entry=window_devices[index];

		if(entry&&entry!=WINDOW_DEVICE_RESERVED&&entry->display==display){
			windowdev=window_device_get_locked((unsigned)index);
			break;
		}
	}
	spinlock_unlock_irqrestore(&window_device_registry_lock,flags);
	return windowdev;
}

window_device*window_device_acquire_display_any(device*display){
	window_device*windowdev=NULL;
	uintn_t flags=spinlock_lock_irqsave(&window_device_registry_lock);
	for(size_t index=0;index<window_device_capacity;index++){
		window_device*entry=window_devices[index];
		if(entry&&entry!=WINDOW_DEVICE_RESERVED&&entry->display==display){
			windowdev=window_device_get_live_locked((unsigned)index);
			if(windowdev)break;
		}
	}
	spinlock_unlock_irqrestore(&window_device_registry_lock,flags);
	return windowdev;
}

bool window_device_registry_is_registered(window_device*windowdev){
	bool registered=false;
	uintn_t flags=spinlock_lock_irqsave(&window_device_registry_lock);
	if(windowdev&&windowdev!=WINDOW_DEVICE_RESERVED&&windowdev->index<window_device_capacity&&
		window_devices[windowdev->index]==windowdev)
		registered=windowdev->registered&&!windowdev->unregistering;
	spinlock_unlock_irqrestore(&window_device_registry_lock,flags);
	return registered;
}

int window_device_registry_reserve(unsigned*result){
	window_device**replacement=NULL,**retired=NULL;
	size_t replacement_capacity=0;
	int r;
	if(unlikely(!result))RET(EINVAL);
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&window_device_registry_lock);
		for(size_t index=0;index<window_device_capacity;index++)if(!window_devices[index]){
			window_devices[index]=WINDOW_DEVICE_RESERVED;
			*result=(unsigned)index;
			r=0;
			goto unlock;
		}
		if(replacement&&replacement_capacity>window_device_capacity){
			size_t index=window_device_capacity;
			if(window_device_capacity)memcpy(
				replacement,window_devices,
				window_device_capacity*sizeof(*replacement)
			);
			retired=window_devices;
			window_devices=replacement;
			window_device_capacity=replacement_capacity;
			replacement=NULL;
			window_devices[index]=WINDOW_DEVICE_RESERVED;
			*result=(unsigned)index;
			r=0;
		}else r=EAGAIN;
		unlock:
		spinlock_unlock_irqrestore(&window_device_registry_lock,flags);
		free(retired);
		retired=NULL;
		if(r!=EAGAIN){
			free(replacement);
			return r;
		}
		free(replacement);
		replacement=NULL;
		flags=spinlock_lock_irqsave(&window_device_registry_lock);
		replacement_capacity=window_device_capacity;
		spinlock_unlock_irqrestore(&window_device_registry_lock,flags);
		if(replacement_capacity>=UINT_MAX)RET(ENOSPC);
		if(!replacement_capacity)replacement_capacity=WINDOW_DEVICE_INITIAL_CAPACITY;
		else if(replacement_capacity>UINT_MAX/2U)replacement_capacity=UINT_MAX;
		else replacement_capacity*=2U;
		if(replacement_capacity>SIZE_MAX/sizeof(*replacement))RET(EOVERFLOW);
		replacement=zalloc(replacement_capacity*sizeof(*replacement));
		if(unlikely(!replacement))RET(ENOMEM);
	}
}

void window_device_registry_release(unsigned index){
	uintn_t flags=spinlock_lock_irqsave(&window_device_registry_lock);
	if(index<window_device_capacity&&window_devices[index]==WINDOW_DEVICE_RESERVED)window_devices[index]=NULL;
	spinlock_unlock_irqrestore(&window_device_registry_lock,flags);
}

int window_device_registry_publish(window_device*windowdev){
	uintn_t flags;
	int r=0;
	if(unlikely(!windowdev))RET(EINVAL);
	flags=spinlock_lock_irqsave(&window_device_registry_lock);
	if(windowdev->index>=window_device_capacity)r=ERANGE;
	else if(window_devices[windowdev->index]!=WINDOW_DEVICE_RESERVED)r=EBUSY;
	else{
		windowdev->registered=true;
		windowdev->unregistering=false;
		window_devices[windowdev->index]=windowdev;
	}
	spinlock_unlock_irqrestore(&window_device_registry_lock,flags);
	return r;
}

void window_device_registry_disable(window_device*windowdev){
	uintn_t flags;
	if(unlikely(!windowdev))return;
	flags=spinlock_lock_irqsave(&window_device_registry_lock);
	if(windowdev->index<window_device_capacity&&window_devices[windowdev->index]==windowdev){
		windowdev->unregistering=true;
		windowdev->registered=false;
	}
	spinlock_unlock_irqrestore(&window_device_registry_lock,flags);
}

void window_device_registry_remove(window_device*windowdev){
	uintn_t flags;
	if(unlikely(!windowdev))return;
	flags=spinlock_lock_irqsave(&window_device_registry_lock);
	windowdev->registered=false;
	windowdev->unregistering=false;
	if(windowdev->index<window_device_capacity&&window_devices[windowdev->index]==windowdev)
		window_devices[windowdev->index]=NULL;
	spinlock_unlock_irqrestore(&window_device_registry_lock,flags);
}

static bool window_device_routable_locked(window_device*windowdev){
	return windowdev&&windowdev!=WINDOW_DEVICE_RESERVED&&windowdev->registered&&
		!windowdev->unregistering&&windowdev->seat&&window_device_identity_valid(windowdev);
}

static window_device*window_device_get_locked(unsigned index){
	window_device*windowdev=index<window_device_capacity?window_devices[index]:NULL;
	if(!window_device_routable_locked(windowdev))return NULL;
	__atomic_add_fetch(&windowdev->input_users,1U,__ATOMIC_ACQUIRE);
	return windowdev;
}

window_device*window_device_acquire_output(unsigned index){
	window_device*windowdev;
	uintn_t flags=spinlock_lock_irqsave(&window_device_registry_lock);
	windowdev=window_device_get_locked(index);
	spinlock_unlock_irqrestore(&window_device_registry_lock,flags);
	return windowdev;
}

window_device*window_device_acquire_next_output(size_t*cursor){
	window_device*windowdev=NULL;
	size_t index;
	uintn_t flags;
	if(unlikely(!cursor))return NULL;
	flags=spinlock_lock_irqsave(&window_device_registry_lock);
	for(index=*cursor;index<window_device_capacity&&!windowdev;index++)
		windowdev=window_device_get_locked((unsigned)index);
	*cursor=index;
	spinlock_unlock_irqrestore(&window_device_registry_lock,flags);
	return windowdev;
}

window_device*window_device_acquire_first_output(void){
	size_t cursor=0;
	return window_device_acquire_next_output(&cursor);
}

window_device*window_device_acquire_adjacent_output(unsigned index,bool next){
	window_device*windowdev=NULL;
	uintn_t flags=spinlock_lock_irqsave(&window_device_registry_lock);
	if(next){
		if(index!=UINT_MAX)for(size_t current=(size_t)index+1U;current<window_device_capacity&&!windowdev;current++)
			windowdev=window_device_get_locked((unsigned)current);
	}else for(size_t current=MIN((size_t)index,window_device_capacity);current&&!windowdev;current--)
		windowdev=window_device_get_locked((unsigned)(current-1U));
	spinlock_unlock_irqrestore(&window_device_registry_lock,flags);
	return windowdev;
}

void window_device_release_output(window_device*windowdev){
	if(unlikely(!windowdev))return;
	WARN_ON(!__atomic_load_n(&windowdev->input_users,__ATOMIC_RELAXED));
	__atomic_sub_fetch(&windowdev->input_users,1U,__ATOMIC_RELEASE);
}
