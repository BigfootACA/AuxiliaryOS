/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"memory-attribute-private.h"

static void destroy(efi_domain*domain,void*data){
	efi_memory_attribute_state*state=data;
	if(state->handle)efi_protocol_remove_handle(domain,state->handle);
	if(state->backing)(void)efi_domain_free_owned(domain,state->backing,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static int create(efi_domain*domain,void**data){
	efi_memory_attribute_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_MEMORY_ATTRIBUTE,EFI_MEMORY_ATTRIBUTE_METHOD_COUNT,&state->stubs);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->backing);
	if(status!=EFI_SUCCESS)goto fail;
	const efi_memory_attribute_protocol protocol={
		.get_memory_attributes=(efi_get_memory_attributes)(state->stubs+EFI_MEMORY_ATTRIBUTE_GET*EFI_PROVIDER_STUB_SIZE),
		.set_memory_attributes=(efi_set_memory_attributes)(state->stubs+EFI_MEMORY_ATTRIBUTE_SET_BITS*EFI_PROVIDER_STUB_SIZE),
		.clear_memory_attributes=(efi_clear_memory_attributes)(state->stubs+EFI_MEMORY_ATTRIBUTE_CLEAR_BITS*EFI_PROVIDER_STUB_SIZE),
	};
	if(mm_copy_to_user(domain->mm,state->backing,&protocol,sizeof(protocol))){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	efi_protocol_binding binding={gEfiMemoryAttributeProtocolGuid,state->backing};
	state->handle=state->backing;
	status=efi_protocol_install_many(domain,&state->handle,&binding,1,false,false,NULL,NULL);
	if(status!=EFI_SUCCESS)goto fail;
	*data=state;
	return 0;
fail:
	destroy(domain,state);
	return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
}

static unsigned argument_count(unsigned method){
	return method<EFI_MEMORY_ATTRIBUTE_METHOD_COUNT?4:0;
}

static efi_status invoke(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_memory_attribute_state*state=data;
	if(method>=EFI_MEMORY_ATTRIBUTE_METHOD_COUNT)return EFI_UNSUPPORTED;
	if(args[0]!=state->backing)return EFI_INVALID_PARAMETER;
	if(method==EFI_MEMORY_ATTRIBUTE_GET){
		if(args[3]>UINTN_MAX||!efi_provider_user_range(domain->mm,args[3],sizeof(uint64_t),VM_WRITE))return EFI_INVALID_PARAMETER;
		uint64_t attributes=0;
		efi_status status=efi_domain_get_memory_attributes(domain,args[1],args[2],&attributes);
		if(status!=EFI_SUCCESS)return status;
		if(mm_copy_to_user(domain->mm,args[3],&attributes,sizeof(attributes)))return EFI_INVALID_PARAMETER;
		return EFI_SUCCESS;
	}
	efi_status status=efi_domain_update_memory_attributes(
		domain,args[1],args[2],args[3],method==EFI_MEMORY_ATTRIBUTE_SET_BITS?EFI_MEMORY_ATTRIBUTE_SET:EFI_MEMORY_ATTRIBUTE_CLEAR
	);
	/* In force before the caller runs again, on any processor. */
	return status==EFI_SUCCESS?efi_domain_apply_translation(domain):status;
}

static const efi_provider_ops memory_attribute_provider={
	.vm_safe=true,
	.type=EFI_PROVIDER_MEMORY_ATTRIBUTE,
	.create=create,
	.destroy=destroy,
	.argument_count=argument_count,
	.invoke=invoke,
};

REGISTER_EFI_PROVIDER(memory_attribute_provider);
