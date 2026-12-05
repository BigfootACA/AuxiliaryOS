/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"hash2-private.h"

typedef struct child_output{
	efi_domain*domain;
	uintn_t address;
}child_output;

static efi_status emit_child(uintn_t handle,void*context){
	child_output*output=context;
	if(mm_copy_to_user(output->domain->mm,output->address,&handle,sizeof(handle)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status free_child(efi_domain*domain,efi_hash2_child*child){
	efi_status status=EFI_SUCCESS;
	crypto_hash_free(child->hash);
	if(child->backing)status=efi_protocol_free_owned_guarded(
		domain,child->backing,1
	);
	free(child);
	return status;
}

efi_status efi_hash2_create_child(efi_domain*domain,efi_hash2_state*state,uint64_t address){
	uintn_t token=0;
	if(address>UINTN_MAX||!efi_provider_user_range(domain->mm,address,sizeof(token),VM_READ|VM_WRITE))return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,&token,address,sizeof(token)))return EFI_INVALID_PARAMETER;
	efi_hash2_child*child=zalloc(sizeof(*child));
	if(!child)return EFI_OUT_OF_RESOURCES;
	efi_status status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&child->backing);
	if(status!=EFI_SUCCESS)goto fail;
	const efi_hash2_protocol protocol={
		.get_hash_size=(efi_hash2_get_size)(state->stubs+EFI_HASH2_GET_SIZE*EFI_PROVIDER_STUB_SIZE),
		.hash=(efi_hash2_hash)(state->stubs+EFI_HASH2_HASH*EFI_PROVIDER_STUB_SIZE),
		.hash_init=(efi_hash2_init)(state->stubs+EFI_HASH2_INIT*EFI_PROVIDER_STUB_SIZE),
		.hash_update=(efi_hash2_update)(state->stubs+EFI_HASH2_UPDATE*EFI_PROVIDER_STUB_SIZE),
		.hash_final=(efi_hash2_final)(state->stubs+EFI_HASH2_FINAL*EFI_PROVIDER_STUB_SIZE),
	};
	if(mm_copy_to_user(domain->mm,child->backing,&protocol,sizeof(protocol))){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	child_output output={domain,address};
	status=efi_protocol_install_child(
		domain,state->handle,&gEfiHash2ServiceBindingProtocolGuid,state->handle,
		&token,&gEfiHash2ProtocolGuid,child->backing,emit_child,&output
	);
	if(status!=EFI_SUCCESS)goto fail;
	child->handle=token;
	list_obj_add(&state->children,&child->node);
	return EFI_SUCCESS;
fail:
	free_child(domain,child);
	return status;
}

efi_status efi_hash2_destroy_child(efi_domain*domain,efi_hash2_state*state,uint64_t handle){
	if(!handle||handle>UINTN_MAX)return EFI_INVALID_PARAMETER;
	for(list*l=list_first(state->children);l;l=list_next(l)){
		container_val(child,l,efi_hash2_child,node);
		if(child->handle!=handle)continue;
		efi_protocol_binding binding={gEfiHash2ProtocolGuid,child->backing};
		efi_status status=efi_protocol_uninstall_many_guarded(
			domain,child->handle,&binding,1,child->backing,1
		);
		if(status!=EFI_SUCCESS)return status;
		/* Removing the last child protocol already drops every controller open.
		 * A borrowed handle retaining other protocols needs its parent close. */
		(void)efi_protocol_close(domain,state->handle,&gEfiHash2ServiceBindingProtocolGuid,state->handle,child->handle);
		list_obj_strip(&state->children,&child->node);
		free_child(domain,child);
		return EFI_SUCCESS;
	}
	return efi_protocol_handle_valid(domain, handle) ? EFI_UNSUPPORTED : EFI_INVALID_PARAMETER;
}

static void remember_child_guard(
	uintn_t*guards,size_t guard_limit,size_t*guard_count,bool*guard_overflow,
	uintn_t backing
){
	if(!backing)return;
	for(size_t i=0;guards&&guard_count&&i<*guard_count;i++)
		if(guards[i]==backing)return;
	if(guards&&guard_count&&*guard_count<guard_limit)
		guards[(*guard_count)++]=backing;
	else if(guard_overflow)*guard_overflow=true;
}

void efi_hash2_clear_children(
	efi_domain*domain,efi_hash2_state*state,uintn_t*guards,size_t guard_limit,
	size_t*guard_count,bool*guard_overflow
){
	while(state->children){
		container_val(child,list_first(state->children),efi_hash2_child,node);
		list_obj_strip(&state->children,&child->node);
		/* Provider teardown runs only after the Runtime bars new calls. */
		efi_status handle_status=efi_protocol_remove_handle(domain,child->handle);
		uintn_t backing=child->backing;
		efi_status backing_status=free_child(domain,child);
		if(handle_status!=EFI_SUCCESS||(backing_status!=EFI_SUCCESS&&
			backing_status!=EFI_NOT_FOUND))remember_child_guard(
			guards,guard_limit,guard_count,guard_overflow,backing
		);
	}
}
