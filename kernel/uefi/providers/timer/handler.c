/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"timer-private.h"

typedef struct efi_timer_registration{
	efi_timer_state*state;
	uint64_t generation;
}efi_timer_registration;

static bool prepare(efi_domain*domain,void*data,uintn_t*arguments,size_t count){
	(void)domain;
	efi_timer_registration*registration=data;
	efi_timer_state*state=registration->state;
	uint64_t now=0;
	if(count!=1||!efi_event_now(&now))return false;
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	bool valid=!state->stop&&!state->paused&&state->source&&state->period&&state->generation==registration->generation;
	uint64_t elapsed=now>=state->delivered?now-state->delivered:0;
	if(valid&&!state->soft&&now<state->not_before)valid=false;
	if(valid){
		arguments[0]=elapsed;
		state->delivered=now;
		if(!state->soft)state->not_before=0;
		state->soft=false;
	}
	spinlock_unlock_irqrestore(&state->lock,flags);
	return valid;
}

static void timer_complete(efi_domain*domain,void*data,efi_status status){
	(void)domain;
	(void)status;
	efi_timer_registration*registration=data;
	wait_queue_wake_all(&registration->state->wait);
}

static void release(efi_domain*domain,void*data){
	(void)domain;
	efi_timer_registration*registration=data;
	efi_timer_state_put(registration->state);
	free(registration);
}

static const efi_notification_call_ops call_ops={.prepare=prepare,.complete=timer_complete,.release=release};

void efi_timer_unregister(efi_timer_state*state){
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	efi_domain_event*source=state->source;
	bool deferred=source&&state->prepared;
	state->source=NULL;
	if(deferred)state->retired=source;
	state->generation++;
	state->soft=false;
	spinlock_unlock_irqrestore(&state->lock,flags);
	if(source){
		efi_notification_source_close(state->domain,source);
		if(!deferred)efi_event_release(state->domain,source);
	}
	wait_queue_wake_all(&state->wait);
}

void efi_timer_release_retired(efi_timer_state*state){
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	efi_domain_event*source=state->retired;
	state->retired=NULL;
	spinlock_unlock_irqrestore(&state->lock,flags);
	if(source)efi_event_release(state->domain,source);
}

efi_status efi_timer_register(efi_timer_state*state,efi_image_record*image,uintn_t function){
	uint64_t now=0;
	if(!image||!efi_event_now(&now))return EFI_DEVICE_ERROR;
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	bool registered=state->source!=NULL,prepared=state->prepared||state->stop;
	uint64_t generation=state->generation+1;
	uint64_t period=state->period;
	spinlock_unlock_irqrestore(&state->lock,flags);
	if(registered)return EFI_ALREADY_STARTED;
	if(prepared)return EFI_ACCESS_DENIED;
	if(period>UINT64_MAX-now)return EFI_DEVICE_ERROR;
	efi_timer_registration*registration=zalloc(sizeof(*registration));
	if(!registration)return EFI_OUT_OF_RESOURCES;
	registration->state=efi_timer_state_ref(state);
	registration->generation=generation;
	efi_notification_call call={
		.count=1,
		.flags=EFI_NOTIFICATION_INTERRUPT,
		.ops=&call_ops,
		.data=registration,
	};
	efi_domain_event*source=NULL;
	efi_status status=efi_notification_source_create(state->domain,image,function,TPL_HIGH_LEVEL,&call,&source);
	if(status!=EFI_SUCCESS){
		release(state->domain,registration);
		return status;
	}
	flags=spinlock_lock_irqsave(&state->lock);
	state->source=source;
	state->generation=generation;
	state->delivered=now;
	state->deadline=now+period;
	state->not_before=now+period;
	state->soft=false;
	spinlock_unlock_irqrestore(&state->lock,flags);
	int error=efi_dispatcher_ensure(state->domain);
	if(!error)error=efi_timer_worker_start(state);
	if(error){
		efi_timer_unregister(state);
		return error==ENOMEM?EFI_OUT_OF_RESOURCES:EFI_DEVICE_ERROR;
	}
	wait_queue_wake_all(&state->wait);
	return EFI_SUCCESS;
}
