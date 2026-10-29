/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"timer-private.h"
#include<kernel/task/handoff.h>

efi_timer_state*efi_timer_state_ref(efi_timer_state*state){
	__atomic_add_fetch(&state->refs,1,__ATOMIC_RELAXED);
	return state;
}

void efi_timer_state_put(efi_timer_state*state){
	if(state&&!__atomic_sub_fetch(&state->refs,1,__ATOMIC_ACQ_REL))free(state);
}

efi_domain_event*efi_timer_source_pin_locked(efi_timer_state*state){
	efi_domain_event*source=NULL;
	if(state->source)(void)efi_event_pin(state->domain,state->source->handle,&source);
	return source;
}

static int worker(void*data){
	efi_timer_state*state=data;
	efi_domain*domain=state->domain;
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	for(;;){
		if(state->stop||!efi_event_live(domain))break;
		uint64_t now=0,delay=0;
		if(!state->paused&&state->source&&state->period){
			if(!efi_event_now(&now))state->period=0;
			else if(now>=state->deadline){
				uint64_t advance=state->period-(now-state->deadline)%state->period;
				if(advance>UINT64_MAX-now)state->period=0;
				else state->deadline=now+advance;
				efi_domain_event*source=state->period?efi_timer_source_pin_locked(state):NULL;
				spinlock_unlock_irqrestore(&state->lock,flags);
				if(source){
					(void)efi_notification_source_signal(domain,source);
					efi_event_release(domain,source);
				}
				flags=spinlock_lock_irqsave(&state->lock);
				continue;
			}
			if(state->period){
				uint64_t remaining=state->deadline-now;
				delay=remaining/EFI_DELAY_UNITS_PER_MS+!!(remaining%EFI_DELAY_UNITS_PER_MS);
			}
		}
		int error=sched_handoff_wait(&state->wait,&state->lock,&flags,delay);
		if(error&&error!=ETIMEDOUT&&error!=EINTR)state->period=0;
	}
	task*pin=state->worker;
	state->worker=NULL;
	state->worker_present=false;
	wait_queue_wake_all(&state->wait);
	spinlock_unlock_irqrestore(&state->lock,flags);
	if(pin)task_put(pin);
	efi_timer_state_put(state);
	efi_domain_unref(domain);
	return 0;
}

int efi_timer_worker_start(efi_timer_state*state){
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	bool present=state->worker_present;
	spinlock_unlock_irqrestore(&state->lock,flags);
	if(present)return 0;
	efi_domain_ref(state->domain);
	efi_timer_state_ref(state);
	task*thread=task_create_kernel("efi-timer",worker,state);
	if(!thread){
		efi_domain_unref(state->domain);
		efi_timer_state_put(state);
		return errno?:ENOMEM;
	}
	(void)task_set_oom_score_adj(thread,OOM_SCORE_ADJ_MIN);
	flags=spinlock_lock_irqsave(&state->lock);
	state->stop=false;
	state->worker_present=true;
	state->worker=task_get(thread);
	spinlock_unlock_irqrestore(&state->lock,flags);
	int result=task_start(thread);
	if(result){
		flags=spinlock_lock_irqsave(&state->lock);
		state->worker_present=false;
		state->worker=NULL;
		spinlock_unlock_irqrestore(&state->lock,flags);
		task_put(thread);
		task_free(thread);
		efi_domain_unref(state->domain);
		efi_timer_state_put(state);
	}
	return result;
}

void efi_timer_worker_stop(efi_timer_state*state){
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	state->stop=true;
	wait_queue_wake_all(&state->wait);
	while(state->worker_present){
		int error=wait_queue_wait_guarded_irqsave(&state->wait,&state->lock,&flags);
		if(error){
			spinlock_unlock_irqrestore(&state->lock,flags);
			task_yield();
			flags=spinlock_lock_irqsave(&state->lock);
		}
	}
	spinlock_unlock_irqrestore(&state->lock,flags);
}
