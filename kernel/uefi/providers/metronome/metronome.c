/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"metronome-private.h"
#include"../../execution/execution-private.h"
#include"../../lib/delay-deadline.h"
#include<efi/protocols/metronome_arch.h>

typedef struct metronome_state{
	uintn_t backing;
	uintn_t stubs;
}metronome_state;

typedef struct metronome_wait{
	efi_image_record*producer;
}metronome_wait;

static void destroy(efi_domain*domain,void*data){
	metronome_state*state=data;
	if(state->backing){
		efi_protocol_remove_handle(domain,state->backing);
		(void)efi_domain_free_owned(domain,state->backing,1);
	}
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static int create(efi_domain*domain,void**data){
	metronome_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	*data=state;
	if(!timer_is_initialized()||timer_read_freq()<EFI_DELAY_UNITS_PER_SECOND/EFI_METRONOME_TICK_PERIOD)return 0;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_METRONOME,METRONOME_METHOD_COUNT,&state->stubs);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->backing);
	if(status!=EFI_SUCCESS)goto fail;
	efi_metronome_arch_protocol protocol={
		.wait_for_tick=(efi_metronome_wait_for_tick)state->stubs,
		.tick_period=EFI_METRONOME_TICK_PERIOD,
	};
	if(mm_copy_to_user(domain->mm,state->backing,&protocol,sizeof(protocol))){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	uintn_t handle=state->backing;
	efi_protocol_binding binding={gEfiMetronomeArchProtocolGuid,state->backing};
	status=efi_protocol_install_many(domain,&handle,&binding,1,false,false,NULL,NULL);
	if(status==EFI_SUCCESS)return 0;
fail:
	destroy(domain,state);
	*data=NULL;
	return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
}

static unsigned argument_count(unsigned method){
	return method==METRONOME_WAIT_FOR_TICK?2:0;
}

static efi_status validate(metronome_state*state,unsigned method,const uint64_t*args){
	if(method!=METRONOME_WAIT_FOR_TICK)return EFI_UNSUPPORTED;
	if(!state->backing||args[0]!=state->backing||args[1]>UINT32_MAX)return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status invoke(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	(void)domain;
	efi_status status=validate(data,method,args);
	if(status!=EFI_SUCCESS)return status;
	return args[1]?EFI_NOT_READY:EFI_SUCCESS;
}

static void release(efi_domain*domain,void*state,void*data){
	(void)domain;
	(void)state;
	metronome_wait*wait=data;
	efi_image_call_put(wait->producer);
	free(wait);
}

static efi_status resume(efi_provider_call*call,void*state,void*data,efi_status status){
	(void)call;
	(void)state;
	(void)data;
	return status;
}

static const efi_provider_continuation_ops wait_ops={.resume=resume,.release=release};

static efi_status begin(efi_provider_call*call,efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_status status=validate(data,method,args);
	if(status!=EFI_SUCCESS||!args[1])return status;
	uint64_t now=0,deadline=0;
	if(!efi_event_now(&now))return EFI_DEVICE_ERROR;
	if(!efi_metronome_deadline(now,args[1],&deadline))return EFI_TIMEOUT;
	uint64_t remaining=deadline-now;
	uintn_t microseconds=remaining/EFI_DELAY_UNITS_PER_US+!!(remaining%EFI_DELAY_UNITS_PER_US);
	metronome_wait*wait=zalloc(sizeof(*wait));
	if(!wait)return EFI_OUT_OF_RESOURCES;
	status=efi_provider_call_bind(call,&wait_ops,wait);
	if(status!=EFI_SUCCESS){
		free(wait);
		return status;
	}
	uintn_t function=domain->stubs+EFI_SVC_STALL*EFI_STUB_SIZE;
	efi_image_record*record=efi_provider_call_image_get(call,function);
	wait->producer=efi_image_callback_pin(record);
	status=EFI_ACCESS_DENIED;
	if(wait->producer)status=efi_provider_call_upcall(call,record,function,&microseconds,1);
	efi_image_unref(record);
	return status;
}

static const efi_provider_ops metronome_provider={
	.type=EFI_PROVIDER_METRONOME,
	.create=create,
	.destroy=destroy,
	.argument_count=argument_count,
	.invoke=invoke,
	.begin=begin,
};

REGISTER_EFI_PROVIDER(metronome_provider);
