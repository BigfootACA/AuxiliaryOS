/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"input-private.h"
#include"../discovery.h"
#include<kernel/task/handoff.h>

void efi_input_wake(void*context){
	efi_input_state*state=context;
	uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
	if(!state->worker_stopping){
		state->worker_pending=true;
		wait_queue_wake_all(&state->worker_wait);
	}
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
}

#ifdef CONFIG_SELFTEST
void efi_input_test_worker_start_error(efi_input_state*state,task*owner,int error){
	if(!state)return;
	uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
	state->worker_test_owner=owner;
	state->worker_test_error=error;
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
}
#endif

static int input_worker(void*context){
	efi_input_state*state=context;
	efi_domain*domain=state->domain;
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
		while(!state->worker_stopping&&!state->worker_pending&&efi_event_live(domain)){
			int r=sched_handoff_wait(&state->worker_wait,&state->worker_lock,&flags,0);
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
		mutex_lock_uninterruptible(&state->devices_lock);
		for(list*l=list_first(state->devices);l;l=list_next(l)){
			container_val(device,l,efi_input_device,node);
			mutex_lock_uninterruptible(&device->lock);
			efi_input_process(device);
			mutex_unlock(&device->lock);
		}
		mutex_unlock(&state->devices_lock);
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
	/* Domain unref may dispose the provider; never read state after it. */
	efi_domain_unref(domain);
	return 0;
}

static int input_worker_start(efi_input_state*state,bool testable){
#ifdef CONFIG_SELFTEST
	if(testable){
		task*current=task_current();
		uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
		bool match=current&&state->worker_test_owner==current&&state->worker_test_error;
		int error=match?state->worker_test_error:0;
		if(match){
			state->worker_test_owner=NULL;
			state->worker_test_error=0;
		}
		spinlock_unlock_irqrestore(&state->worker_lock,flags);
		if(match)return error;
	}
#else
	(void)testable;
#endif
	if(!efi_event_live(state->domain))return ECANCELED;
	uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
	bool present=state->worker_present;
	spinlock_unlock_irqrestore(&state->worker_lock,flags);
	if(present)return 0;
	mutex_lock_uninterruptible(&state->devices_lock);
	bool input=false;
	for(list*l=list_first(state->devices);l;l=list_next(l)){
		container_val(device,l,efi_input_device,node);
		if(device->subscription&&device->present)input=true;
	}
	mutex_unlock(&state->devices_lock);
	if(!input)return 0;
	efi_domain_ref(state->domain);
	task*worker=task_create_kernel("efi-physical-input",input_worker,state);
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

int efi_input_worker_start(efi_input_state*state){
	return input_worker_start(state,true);
}

int efi_input_worker_start_refresh(efi_input_state*state){
	return input_worker_start(state,false);
}

efi_status efi_input_worker_ensure(efi_input_state*state){
	if(!state)return EFI_DEVICE_ERROR;
	int r=efi_input_worker_start(state);
	if(!r)return EFI_SUCCESS;
	if(r==ECANCELED||!efi_event_live(state->domain))return EFI_ABORTED;
	if(r==ENOMEM)return EFI_OUT_OF_RESOURCES;
	return EFI_DEVICE_ERROR;
}

void efi_input_worker_stop(efi_input_state*state){
	uintn_t flags=spinlock_lock_irqsave(&state->worker_lock);
	state->worker_stopping=true;
	state->worker_pending=false;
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
