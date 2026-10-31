/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-mp"
#include"../provider-private.h"
#include"../call-private.h"
#include"mp-services-private.h"
#include"../../execution/execution-private.h"
#include<kernel/soc/cpu.h>

typedef struct efi_mp_state efi_mp_state;

typedef struct efi_mp_processor{
	efi_processor_information info;
	unsigned cpu_index;
	bool enabled;
	bool healthy;
}efi_mp_processor;

struct efi_mp_state{
	efi_domain*domain;
	spinlock lock;
	efi_mp_processor*processors;
	size_t count;
	size_t enabled;
	size_t bsp;
	uintn_t backing;
	uintn_t stubs;
	uintn_t handle;
	bool published;
};

static efi_mp_processor*mp_processor_for_number(efi_mp_state*state,uintn_t number){
	return number<state->count?&state->processors[number]:NULL;
}

static bool mp_user_range(efi_domain*domain,uintn_t address,size_t size,uint32_t permissions){
	return efi_provider_user_range(domain->mm,address,size,permissions);
}

static uint32_t mp_status(const efi_mp_state*state,const efi_mp_processor*processor){
	uint32_t status=0;
	if(processor==&state->processors[state->bsp])status|=PROCESSOR_AS_BSP_BIT;
	if(processor->enabled)status|=PROCESSOR_ENABLED_BIT;
	if(processor->healthy)status|=PROCESSOR_HEALTH_STATUS_BIT;
	return status;
}

static efi_status mp_get_number(efi_mp_state*state,const uint64_t*args){
	if(!args[1]||!args[2])return EFI_INVALID_PARAMETER;
	if(!mp_user_range(state->domain,args[1],sizeof(uintn_t),VM_WRITE)||
		!mp_user_range(state->domain,args[2],sizeof(uintn_t),VM_WRITE))return EFI_INVALID_PARAMETER;
	uintn_t count=state->count,enabled=state->enabled;
	if(mm_copy_to_user(state->domain->mm,args[1],&count,sizeof(count)))return EFI_INVALID_PARAMETER;
	if(mm_copy_to_user(state->domain->mm,args[2],&enabled,sizeof(enabled)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status mp_get_info(efi_mp_state*state,const uint64_t*args){
	uintn_t number=args[1]&~(uintn_t)CPU_V2_EXTENDED_TOPOLOGY;
	if(!args[2]||!mp_user_range(state->domain,args[2],sizeof(efi_processor_information),VM_WRITE))
		return EFI_INVALID_PARAMETER;
	efi_mp_processor*processor=mp_processor_for_number(state,number);
	if(!processor)return EFI_NOT_FOUND;
	efi_processor_information info=processor->info;
	info.status_flag=mp_status(state,processor);
	return mm_copy_to_user(state->domain->mm,args[2],&info,sizeof(info))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
}

static efi_status mp_enable_disable(efi_domain*domain,efi_mp_state*state,const uint64_t*args){
	uintn_t number=args[1];
	efi_mp_processor*processor=mp_processor_for_number(state,number);
	if(!processor)return EFI_NOT_FOUND;
	if(number==state->bsp)return EFI_INVALID_PARAMETER;
	bool enable=args[2]!=0;
	bool healthy=processor->healthy;
	if(args[3]){
		if(!mp_user_range(domain,args[3],sizeof(uint32_t),VM_READ))return EFI_INVALID_PARAMETER;
		uint32_t health;
		if(mm_copy_from_user(domain->mm,&health,args[3],sizeof(health)))return EFI_INVALID_PARAMETER;
		healthy=!!(health&PROCESSOR_HEALTH_STATUS_BIT);
	}
	spinlock_lock(&state->lock);
	if(processor->enabled!=enable){
		processor->enabled=enable;
		if(enable)state->enabled++;
		else if(state->enabled)state->enabled--;
	}
	processor->healthy=healthy;
	spinlock_unlock(&state->lock);
	return EFI_SUCCESS;
}

static efi_status mp_invoke(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_mp_state*state=data;
	if(method>=EFI_MP_METHOD_COUNT||!state->backing||args[0]!=state->backing)
		return EFI_INVALID_PARAMETER;
	switch(method){
		case EFI_MP_GET_NUMBER_OF_PROCESSORS:return mp_get_number(state,args);
		case EFI_MP_GET_PROCESSOR_INFO:return mp_get_info(state,args);
		case EFI_MP_ENABLE_DISABLE_AP:return mp_enable_disable(domain,state,args);
		case EFI_MP_WHO_AM_I:
			if(!args[1]||!mp_user_range(domain,args[1],sizeof(uintn_t),VM_WRITE))
				return EFI_INVALID_PARAMETER;
			return mm_copy_to_user(domain->mm,args[1],&state->bsp,sizeof(state->bsp))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
		case EFI_MP_SWITCH_BSP:return EFI_UNSUPPORTED;
		default:return EFI_UNSUPPORTED;
	}
}

static void mp_processor_information(efi_processor_information*info,uint64_t mpidr,uint64_t fallback){
	memzero(info,sizeof(*info));
	uint64_t id=mpidr?mpidr:fallback;
	info->processor_id=id&UINT64_C(0xff00ffffff);
	uint32_t aff0=(uint32_t)(id&0xffU);
	uint32_t aff1=(uint32_t)((id>>8)&0xffU);
	uint32_t aff2=(uint32_t)((id>>16)&0xffU);
	uint32_t aff3=(uint32_t)((id>>32)&0xffU);
	if(id&CPU_V2_EXTENDED_TOPOLOGY){
		info->location.package=aff2;
		info->location.core=aff1;
		info->location.thread=aff0;
		info->extended_information.location2.package=aff3;
		info->extended_information.location2.die=aff2;
		info->extended_information.location2.core=aff1;
		info->extended_information.location2.thread=aff0;
	}else{
		info->location.package=aff1;
		info->location.core=aff0;
		info->location.thread=0;
		info->extended_information.location2.package=aff2;
		info->extended_information.location2.die=aff1;
		info->extended_information.location2.core=aff0;
		info->extended_information.location2.thread=0;
	}
}

static void mp_destroy(efi_domain*domain,void*data){
	efi_mp_state*state=data;
	if(!state)return;
	if(state->published)efi_protocol_remove_handle(domain,state->handle);
	if(state->backing)(void)efi_domain_free_owned(domain,state->backing,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state->processors);
	free(state);
}

static int mp_create(efi_domain*domain,void**output){
#if defined(HAVE_cpu_context_aarch64)
	efi_mp_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	state->domain=domain;
	state->lock=(spinlock)spinlock_initiator;
	cpu*current=cpu_get_current();
	size_t count=0;
	for(size_t i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		cpu*processor=cpus_virt_map[i];
		if(processor&&processor->status==CPU_RUNNING)count++;
	}
	if(!count)goto fail;
	state->processors=zalloc(count*sizeof(*state->processors));
	if(!state->processors)goto fail;
	size_t at=0,bsp=0;
	for(size_t i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		cpu*processor=cpus_virt_map[i];
		if(!processor||processor->status!=CPU_RUNNING)continue;
		efi_mp_processor*entry=&state->processors[at];
		entry->cpu_index=processor->index;
		entry->enabled=true;
		entry->healthy=true;
		mp_processor_information(&entry->info,processor->cpu_id,processor->cpu_id);
		if(processor==current)bsp=at;
		at++;
	}
	state->count=count;
	state->enabled=count;
	state->bsp=bsp;
	efi_status status=efi_provider_stubs_create(
		domain,EFI_PROVIDER_MP_SERVICES,EFI_MP_METHOD_COUNT,&state->stubs
	);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(
		domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->backing
	);
	if(status!=EFI_SUCCESS)goto fail;
	efi_mp_services_protocol protocol={
		.get_number_of_processors=(efi_mp_get_number_of_processors)state->stubs,
		.get_processor_info=(efi_mp_get_processor_info)(state->stubs+EFI_PROVIDER_STUB_SIZE),
		.startup_all_aps=(efi_mp_startup_all_aps)(state->stubs+2*EFI_PROVIDER_STUB_SIZE),
		.startup_this_ap=(efi_mp_startup_this_ap)(state->stubs+3*EFI_PROVIDER_STUB_SIZE),
		.switch_bsp=(efi_mp_switch_bsp)(state->stubs+4*EFI_PROVIDER_STUB_SIZE),
		.enable_disable_ap=(efi_mp_enable_disable_ap)(state->stubs+5*EFI_PROVIDER_STUB_SIZE),
		.who_am_i=(efi_mp_who_am_i)(state->stubs+6*EFI_PROVIDER_STUB_SIZE),
	};
	if(mm_copy_to_user(domain->mm,state->backing,&protocol,sizeof(protocol))){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	uintn_t handle=state->backing;
	efi_protocol_binding binding={gEfiMpServiceProtocolGuid,state->backing};
	status=efi_protocol_install_many(domain,&handle,&binding,1,false,false,NULL,NULL);
	if(status!=EFI_SUCCESS)goto fail;
	state->handle=handle;
	state->published=true;
	*output=state;
	return 0;
fail:
	mp_destroy(domain,state);
	return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
#else
	(void)domain;
	(void)output;
	return ENOTSUP;
#endif
}

static unsigned mp_argument_count(unsigned method){
	static const uint8_t counts[EFI_MP_METHOD_COUNT]={3,3,7,7,3,4,2};
	return method<EFI_MP_METHOD_COUNT?counts[method]:0;
}

static efi_status mp_begin(efi_provider_call*call,efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	(void)call;
	return mp_invoke(domain,data,method,args);
}

static const efi_provider_ops mp_services_provider={
	.type=EFI_PROVIDER_MP_SERVICES,
	.create=mp_create,
	.destroy=mp_destroy,
	.argument_count=mp_argument_count,
	.invoke=mp_invoke,
	.begin=mp_begin,
	.concurrent_calls=true,
};

REGISTER_EFI_PROVIDER(mp_services_provider);
