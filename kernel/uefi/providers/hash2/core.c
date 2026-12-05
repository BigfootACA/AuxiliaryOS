/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"hash2-private.h"

static void destroy_hash2(efi_domain*domain,void*data){
	efi_hash2_state*state=data;
	uintn_t*child_guards=calloc(EFI_PROTOCOL_LIMIT,sizeof(*child_guards));
	size_t child_guard_count=0;
	bool child_guard_overflow=false;
	efi_hash2_clear_children(
		domain,state,child_guards,EFI_PROTOCOL_LIMIT,&child_guard_count,
		&child_guard_overflow
	);
	if(state->handle)(void)efi_protocol_remove_handle(domain,state->handle);
	efi_status backing_free=state->backing?
		efi_protocol_free_owned_guarded(domain,state->backing,1):EFI_SUCCESS;
	if(state->stubs){
		if(backing_free!=EFI_SUCCESS&&state->backing){
			if(child_guards&&child_guard_count<EFI_PROTOCOL_LIMIT)
				child_guards[child_guard_count++]=state->backing;
			else child_guard_overflow=true;
		}
		if(child_guards&&child_guard_count&&!child_guard_overflow)
			(void)efi_protocol_defer_owned_free_many(
				domain,state->stubs,1,child_guards,child_guard_count
			);
		else if(!child_guard_overflow)
			(void)efi_protocol_free_owned_guarded(domain,state->stubs,1);
	}
	free(child_guards);
	free(state);
}

static int create_hash2(efi_domain*domain,void**output){
	efi_hash2_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_HASH2,EFI_HASH2_METHOD_COUNT,&state->stubs);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->backing);
	if(status!=EFI_SUCCESS)goto fail;
	const efi_service_binding_protocol binding={
		.create_child=(efi_service_create_child)state->stubs,
		.destroy_child=(efi_service_destroy_child)(state->stubs+EFI_HASH2_DESTROY_CHILD*EFI_PROVIDER_STUB_SIZE),
	};
	if(mm_copy_to_user(domain->mm,state->backing,&binding,sizeof(binding))){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	state->handle=state->backing;
	const efi_protocol_binding protocol={gEfiHash2ServiceBindingProtocolGuid,state->backing};
	status=efi_protocol_install_many(domain,&state->handle,&protocol,1,false,false,NULL,NULL);
	if(status!=EFI_SUCCESS)goto fail;
	*output=state;
	return 0;
fail:
	destroy_hash2(domain,state);
	return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
}

static unsigned hash2_argument_count(unsigned method){
	static const uint8_t counts[EFI_HASH2_METHOD_COUNT]={2,2,3,5,2,3,2};
	return method<EFI_HASH2_METHOD_COUNT?counts[method]:0;
}

static efi_status invoke_hash2(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_hash2_state*state=data;
	if(method>=EFI_HASH2_METHOD_COUNT)return EFI_UNSUPPORTED;
	if(method==EFI_HASH2_CREATE_CHILD||method==EFI_HASH2_DESTROY_CHILD){
		if(args[0]!=state->backing)return EFI_INVALID_PARAMETER;
		if(method==EFI_HASH2_CREATE_CHILD)return efi_hash2_create_child(domain,state,args[1]);
		return efi_hash2_destroy_child(domain,state,args[1]);
	}
	for(list*l=list_first(state->children);l;l=list_next(l)){
		container_val(child,l,efi_hash2_child,node);
		if(args[0]==child->backing)return efi_hash2_service(domain,child,(efi_hash2_method)method,args);
	}
	return EFI_INVALID_PARAMETER;
}

static const efi_provider_ops hash2_provider={
	.vm_safe=true,
	.type=EFI_PROVIDER_HASH2,
	.create=create_hash2,
	.destroy=destroy_hash2,
	.argument_count=hash2_argument_count,
	.invoke=invoke_hash2,
};

REGISTER_EFI_PROVIDER(hash2_provider);
