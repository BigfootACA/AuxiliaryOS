/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"console-private.h"
#include"../discovery.h"
#include<kernel/task/handoff.h>

void efi_console_rx_wake(void*context){
	efi_console_state*state=context;
	uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
	if(!state->worker_stopping){
		state->worker_pending=true;
		wait_queue_wake_all(&state->worker_wait);
	}
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
}

static int console_worker(void*context){
	efi_console_state*state=context;
	efi_domain*domain=state->domain;
	uint64_t delay=0;
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
		while(!state->worker_stopping&&!state->worker_pending&&efi_event_live(domain)){
			int r;
			r=sched_handoff_wait(&state->worker_wait,&state->worker_lock,&flags,delay);
			if(r==ETIMEDOUT)break;
			if(r){
				spinlock_unlock_irqrestore(&state->worker_lock,flags);
				task_yield();
				flags=spinlock_lock_irqsave(&state->worker_lock);
			}
		}
		if(state->worker_stopping||!efi_event_live(domain)){
			spinlock_unlock_irqrestore(&state->worker_lock,flags);
			break;
		}
		state->worker_pending=false;
		spinlock_unlock_irqrestore(&state->worker_lock,flags);
		uint64_t now=timer_read_milliseconds();
		delay=0;
		mutex_lock_uninterruptible(&state->devices_lock);
		for(unsigned source=0;source<2;source++)for(list*l=list_first(source?state->inputs:state->devices);l;l=list_next(l)){
			container_val(device,l,efi_console_device,node);
			if(!device->keys_rx&&!device->stream)continue;
			efi_console_process_input(device,now);
			if(device->stream&&(!delay||delay>10))delay=10;
			spinlock_lock(&device->key_lock);
			if(device->decoder.escape!=EFI_TERMINAL_ESCAPE_NONE){
				uint64_t remaining=device->decoder.escape_deadline>now?device->decoder.escape_deadline-now:1;
				if(!delay||remaining<delay)delay=remaining;
			}
			spinlock_unlock(&device->key_lock);
		}
		mutex_unlock(&state->devices_lock);
		/* Dispatcher startup remains outside provider/device locks and uses the existing lifecycle drain. */
		efi_provider_discovery_schedule(domain);
	}
	uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
	task*pin=state->worker;
	state->worker=NULL;
	state->worker_present=false;
	state->worker_pending=false;
	wait_queue_wake_all(&state->worker_wait);
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
	if(pin)task_put(pin);
	/* The last unref may dispose the provider; never access state afterwards. */
	efi_domain_unref(domain);
	return 0;
}

/*
 * The caller holds devices_lock, which serializes worker start, selection,
 * and subscription changes against the quiesce path.
 */
int efi_console_worker_start_locked(efi_console_state*state){
	if(!efi_event_live(state->domain))return ECANCELED;
	uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
	if(state->worker_present){
		spinlock_unlock_irqrestore(&state->worker_lock,flags);
		return 0;
	}
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
	bool input=state->inputs!=NULL;
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_console_device,node);
		if(device->keys_rx||device->stream)input=true;
	}
	if(!input)return 0;
	efi_domain_ref(state->domain);
	task*worker=task_create_kernel("efi-console-input",console_worker,state);
	if(!worker){
		efi_domain_unref(state->domain);
		return errno?:ENOMEM;
	}
	(void)task_set_oom_score_adj(worker,OOM_SCORE_ADJ_MIN);
	flags=spinlock_lock_irqsave(&state->worker_lock);
	if(state->worker_present||!efi_event_live(state->domain)){
		int r=efi_event_live(state->domain)?0:ECANCELED;
		spinlock_unlock_irqrestore(&state->worker_lock,flags);
		task_free(worker);
		efi_domain_unref(state->domain);
		return r;
	}
	state->worker=task_get(worker);
	state->worker_present=true;
	state->worker_stopping=false;
	state->worker_pending=true;
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
	int r=task_start(worker);
	if(!r)return 0;
	flags=spinlock_lock_irqsave(&state->worker_lock);
	state->worker=NULL;
	state->worker_present=false;
	state->worker_pending=false;
	wait_queue_wake_all(&state->worker_wait);
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
	task_put(worker);
	task_free(worker);
	efi_domain_unref(state->domain);
	return r;
}

int efi_console_worker_start(efi_console_state*state){
	mutex_lock_uninterruptible(&state->devices_lock);
	int r=efi_console_worker_start_locked(state);
	mutex_unlock(&state->devices_lock);
	return r;
}

void efi_console_worker_stop(efi_console_state*state){
	uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
	while(state->worker_present){
		state->worker_stopping=true;
		state->worker_pending=false;
		wait_queue_wake_all(&state->worker_wait);
		int r=wait_queue_wait_guarded_irqsave(&state->worker_wait,&state->worker_lock,&flags);
		if(r){
			spinlock_unlock_irqrestore(&state->worker_lock,flags);
			task_yield();
			flags=spinlock_lock_irqsave(&state->worker_lock);
		}
	}
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
}
