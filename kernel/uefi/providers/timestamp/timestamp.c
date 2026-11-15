#include"timestamp-private.h"
#include"../../lib/time-counter.h"
#include<kernel/firmware/efi-protocol.h>
#include<efi/protocols/timestamp.h>
#if defined(HAVE_cpu_context_aarch64)
#include<platform.h>
#endif

typedef struct efi_timestamp_state{
	uintn_t backing;
	uintn_t stubs;
	uint64_t frequency;
}efi_timestamp_state;

static void destroy(efi_domain*domain,void*data){
	efi_timestamp_state*state=data;
	if(!state)return;
	if(state->backing){
		efi_protocol_remove_handle(domain,state->backing);
		(void)efi_domain_free_owned(domain,state->backing,1);
	}
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static int create(efi_domain*domain,void**data){
	efi_timestamp_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	*data=state;
#if defined(HAVE_cpu_context_aarch64)
	state->frequency=arm_read_cntfrq();
#endif
	if(!state->frequency)return 0;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_TIMESTAMP,
		EFI_TIMESTAMP_METHOD_COUNT,&state->stubs);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,
		VM_READ|VM_WRITE,&state->backing);
	if(status!=EFI_SUCCESS)goto fail;
	efi_timestamp_protocol protocol={
		.get_timestamp=(timestamp_get)state->stubs,
		.get_properties=(timestamp_get_properties)(state->stubs+EFI_PROVIDER_STUB_SIZE),
	};
	if(mm_copy_to_user(domain->mm,state->backing,&protocol,sizeof(protocol))){
		status=EFI_DEVICE_ERROR;
		goto fail;
	}
	{
		efi_protocol_binding binding={gEfiTimestampProtocolGuid,state->backing};
		status=efi_protocol_install_many(domain,&state->backing,&binding,1,false,false,NULL,NULL);
	}
	if(status==EFI_SUCCESS)return 0;
fail:
	destroy(domain,state);
	*data=NULL;
	return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
}

static unsigned argument_count(unsigned method){
	if(method==EFI_TIMESTAMP_GET)return EFI_PROVIDER_NO_ARGUMENTS;
	return method==EFI_TIMESTAMP_GET_PROPERTIES?1:0;
}

static efi_status invoke(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_timestamp_state*state=data;
	if(method!=EFI_TIMESTAMP_GET_PROPERTIES||!state->backing||
		!args[0]||!efi_provider_user_range(domain->mm,args[0],sizeof(efi_timestamp_properties),VM_WRITE))
		return EFI_INVALID_PARAMETER;
	efi_timestamp_properties properties={.frequency=state->frequency,.end_value=EFI_ARM64_COUNTER_MASK};
	return mm_copy_to_user(domain->mm,args[0],&properties,sizeof(properties))?
		EFI_INVALID_PARAMETER:EFI_SUCCESS;
}

static efi_status invoke_result(efi_domain*domain,void*data,unsigned method,
	const uint64_t*args,uintn_t*result){
	(void)domain;
	efi_timestamp_state*state=data;
	if(method!=EFI_TIMESTAMP_GET||!state->backing||!result||!args)return EFI_INVALID_PARAMETER;
	uint64_t counter;
	if(!efi_clock_counter_read(EFI_CLOCK_PHYSICAL_COUNTER,&counter))return EFI_DEVICE_ERROR;
	*result=counter;
	return EFI_SUCCESS;
}

static bool returns_value(unsigned method){
	return method==EFI_TIMESTAMP_GET;
}

static const efi_provider_ops timestamp_provider={
	.type=EFI_PROVIDER_TIMESTAMP,
	.create=create,
	.destroy=destroy,
	.argument_count=argument_count,
	.invoke=invoke,
	.invoke_result=invoke_result,
	.returns_value=returns_value,
};

REGISTER_EFI_PROVIDER(timestamp_provider);
