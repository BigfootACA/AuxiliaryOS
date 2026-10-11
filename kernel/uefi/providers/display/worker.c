/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"display-private.h"
#include<kernel/task/handoff.h>

#define EFI_DISPLAY_REFRESH_MS 16U

int efi_display_refresh_pixels(efi_display_device*device){
	if(!device->region||!device->surface||!device->present||!display_surface_active(device->surface))return 0;
	if(!memcmp(device->shadow,device->pixels.buffer,device->size))return 0;
	area dirty={{0,0},{device->pixels.width,device->pixels.height}};
	/* Snapshot before presenting so stores racing the backend transfer get another refresh. */
	memcpy(device->shadow,device->pixels.buffer,device->size);
	int r=display_surface_refresh(device->surface,&dirty);
	if(r)device->shadow[0]=((uint8_t*)device->pixels.buffer)[0]^UINT8_MAX;
	return r;
}

static int display_worker(void*data){
	efi_display_state*state=data;
	efi_domain*domain=state->domain;
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
		if(state->stop||!efi_event_live(domain)){
			spinlock_unlock_irqrestore(&state->worker_lock,flags);
			break;
		}
		spinlock_unlock_irqrestore(&state->worker_lock,flags);
		mutex_lock_uninterruptible(&state->devices_lock);
		for(list*l=list_first(state->devices);l;l=list_next(l)){
			container_val(device,l,efi_display_device,node);
			mutex_lock_uninterruptible(&device->lock);
			(void)efi_display_refresh_pixels(device);
			mutex_unlock(&device->lock);
		}
		mutex_unlock(&state->devices_lock);
		flags=spinlock_lock_irqsave(&state->worker_lock);
		if(!state->stop)(void)sched_handoff_wait(
			&state->worker_wait,&state->worker_lock,&flags,EFI_DISPLAY_REFRESH_MS
		);
		spinlock_unlock_irqrestore(&state->worker_lock,flags);
	}
	uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
	task*pin=state->worker;
	state->worker=NULL;
	state->worker_present=false;
	wait_queue_wake_all(&state->worker_wait);
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
	if(pin)task_put(pin);
	/* Runtime unref can destroy provider storage; never access state after this. */
	efi_domain_unref(domain);
	return 0;
}

int efi_display_worker_start(efi_display_state*state){
	uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
	bool present=state->worker_present;
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
	if(present)return 0;
	efi_domain_ref(state->domain);
	task*worker=task_create_kernel("efi-display-refresh",display_worker,state);
	if(!worker){
		efi_domain_unref(state->domain);
		return errno?:ENOMEM;
	}
	(void)task_set_oom_score_adj(worker,OOM_SCORE_ADJ_MIN);
	flags=spinlock_lock_irqsave(&state->worker_lock);
	state->stop=false;
	state->worker_present=true;
	state->worker=task_get(worker);
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
	int r=task_start(worker);
	if(r){
		flags=spinlock_lock_irqsave(&state->worker_lock);
		state->worker=NULL;
		state->worker_present=false;
		spinlock_unlock_irqrestore(&state->worker_lock,flags);
		task_put(worker);
		task_free(worker);
		efi_domain_unref(state->domain);
	}
	return r;
}

void efi_display_worker_stop(efi_display_state*state){
	uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
	state->stop=true;
	wait_queue_wake_all(&state->worker_wait);
	while(state->worker_present){
		int r=wait_queue_wait_guarded_irqsave(&state->worker_wait,&state->worker_lock,&flags);
		if(r){
			spinlock_unlock_irqrestore(&state->worker_lock,flags);
			task_yield();
			flags=spinlock_lock_irqsave(&state->worker_lock);
		}
	}
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
}
