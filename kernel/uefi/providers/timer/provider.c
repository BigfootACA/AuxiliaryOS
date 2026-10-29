/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"timer-private.h"
#include<kernel/time/clockevent.h>

static void quiesce(efi_domain*domain,void*data){
	(void)domain;
	efi_timer_state*state=data;
	efi_timer_worker_stop(state);
	efi_timer_unregister(state);
	efi_timer_release_retired(state);
}

static void destroy(efi_domain*domain,void*data){
	efi_timer_state*state=data;
	quiesce(domain,state);
	if(state->backing){
		efi_protocol_remove_handle(domain,state->backing);
		(void)efi_domain_free_owned(domain,state->backing,1);
	}
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	efi_timer_state_put(state);
}

static int create(efi_domain*domain,void**output){
	efi_timer_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	state->domain=domain;
	state->refs=1;
	state->lock=(spinlock)spinlock_initiator;
	state->wait=(wait_queue)wait_queue_initiator("efi-timer");
	*output=state;
	clockevent_device*event=clockevent_get_current();
	if(!timer_is_initialized()||!clockevent_is_initialized()||!event||!event->frequency||!event->tick_cycles)return 0;
	if(event->tick_cycles>UINT64_MAX/EFI_DELAY_UNITS_PER_SECOND)return 0;
	uint64_t units=event->tick_cycles*EFI_DELAY_UNITS_PER_SECOND;
	state->resolution=MAX(units/event->frequency+!!(units%event->frequency),EFI_DELAY_UNITS_PER_MS);
	state->period=state->resolution;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_TIMER,EFI_TIMER_METHOD_COUNT,&state->stubs);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->backing);
	if(status!=EFI_SUCCESS)goto fail;
	efi_timer_arch_protocol protocol={
		.register_handler=(efi_timer_arch_register_handler)(state->stubs+EFI_TIMER_REGISTER_HANDLER*EFI_PROVIDER_STUB_SIZE),
		.set_timer_period=(efi_timer_arch_set_period)(state->stubs+EFI_TIMER_SET_PERIOD*EFI_PROVIDER_STUB_SIZE),
		.get_timer_period=(efi_timer_arch_get_period)(state->stubs+EFI_TIMER_GET_PERIOD*EFI_PROVIDER_STUB_SIZE),
		.generate_soft_interrupt=(efi_timer_arch_soft_interrupt)(state->stubs+EFI_TIMER_SOFT_INTERRUPT*EFI_PROVIDER_STUB_SIZE),
	};
	if(mm_copy_to_user(domain->mm,state->backing,&protocol,sizeof(protocol))){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	uintn_t handle=state->backing;
	efi_protocol_binding binding={gEfiTimerArchProtocolGuid,state->backing};
	status=efi_protocol_install_many(domain,&handle,&binding,1,false,false,NULL,NULL);
	if(status==EFI_SUCCESS)return 0;
fail:
	destroy(domain,state);
	*output=NULL;
	return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
}

static unsigned argument_count(unsigned method){
	if(method<=EFI_TIMER_GET_PERIOD)return 2;
	return method==EFI_TIMER_SOFT_INTERRUPT?1:0;
}

static bool needs_context(unsigned method,const uint64_t*args){
	return method==EFI_TIMER_REGISTER_HANDLER&&args[1];
}

static efi_status invoke(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_timer_state*state=data;
	if(method>=EFI_TIMER_METHOD_COUNT)return EFI_UNSUPPORTED;
	if(!state->backing||args[0]!=state->backing)return EFI_INVALID_PARAMETER;
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	bool registered=state->source!=NULL;
	bool prepared=state->prepared;
	uint64_t period=state->period,resolution=state->resolution;
	spinlock_unlock_irqrestore(&state->lock,flags);
	if(method==EFI_TIMER_REGISTER_HANDLER){
		if(args[1])return prepared?EFI_ACCESS_DENIED:registered?EFI_ALREADY_STARTED:EFI_NOT_READY;
		if(!registered)return EFI_INVALID_PARAMETER;
		efi_timer_unregister(state);
		return EFI_SUCCESS;
	}
	if(method==EFI_TIMER_GET_PERIOD){
		if(args[1]>UINTN_MAX||!efi_provider_user_range(domain->mm,args[1],sizeof(period),VM_WRITE))return EFI_INVALID_PARAMETER;
		return mm_copy_to_user(domain->mm,args[1],&period,sizeof(period))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
	}
	if(prepared&&(method==EFI_TIMER_SOFT_INTERRUPT||args[1]))return EFI_ACCESS_DENIED;
	if(method==EFI_TIMER_SET_PERIOD){
		period=args[1];
		uint64_t now=0;
		if(!efi_event_now(&now))return EFI_DEVICE_ERROR;
		if(period){
			uint64_t extra=period%resolution?resolution-period%resolution:0;
			if(extra>UINT64_MAX-period||period+extra>UINT64_MAX-now)return EFI_DEVICE_ERROR;
			period+=extra;
		}
		flags=spinlock_lock_irqsave(&state->lock);
		state->period=period;
		state->deadline=now+period;
		state->delivered=now;
		state->not_before=period?now+period:0;
		state->soft=false;
		efi_domain_event*source=efi_timer_source_pin_locked(state);
		spinlock_unlock_irqrestore(&state->lock,flags);
		if(source){
			efi_notification_source_reset(domain,source);
			efi_event_release(domain,source);
		}
		wait_queue_wake_all(&state->wait);
		return EFI_SUCCESS;
	}
	flags=spinlock_lock_irqsave(&state->lock);
	efi_domain_event*source=NULL;
	if(state->period&&!state->paused&&state->source){
		state->soft=true;
		source=efi_timer_source_pin_locked(state);
	}
	spinlock_unlock_irqrestore(&state->lock,flags);
	if(!source)return EFI_SUCCESS;
	efi_status status=efi_notification_source_signal(domain,source);
	efi_event_release(domain,source);
	return status;
}

static efi_status begin(efi_provider_call*call,efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	if(method!=EFI_TIMER_REGISTER_HANDLER||!args[1])return invoke(domain,data,method,args);
	efi_timer_state*state=data;
	if(!state->backing||args[0]!=state->backing||args[1]>UINTN_MAX||!efi_guest_address_valid(domain->mm,args[1]))return EFI_INVALID_PARAMETER;
	efi_image_record*image=efi_provider_call_image_get(call,args[1]);
	efi_status status=efi_timer_register(state,image,args[1]);
	efi_image_unref(image);
	return status;
}

static void image_remove(efi_domain*domain,void*data,efi_image_record*image){
	(void)domain;
	efi_timer_state*state=data;
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	bool owner=state->source&&state->source->image_record==image;
	spinlock_unlock_irqrestore(&state->lock,flags);
	if(owner)efi_timer_unregister(state);
}

static const efi_provider_ops timer_provider={
	.type=EFI_PROVIDER_TIMER,
	.create=create,
	.quiesce=quiesce,
	.destroy=destroy,
	.image_remove=image_remove,
	.argument_count=argument_count,
	.invoke=invoke,
	.begin=begin,
	.needs_context=needs_context,
	.handoff_calls=true,
	.handoff=&efi_timer_handoff_ops,
};

REGISTER_EFI_PROVIDER(timer_provider);
