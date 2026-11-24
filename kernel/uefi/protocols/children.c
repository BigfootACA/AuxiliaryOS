/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"protocol-private.h"

efi_status efi_protocol_install_child(
	efi_domain*domain,uintn_t parent,const efi_guid*parent_guid,uintn_t agent,
	uintn_t*child,const efi_guid*child_guid,uintn_t interface,efi_protocol_handle_emit emit,void*context
){
	if(!domain||!parent_guid||!child||!child_guid||!interface)return EFI_INVALID_PARAMETER;
	efi_protocol_binding binding={*child_guid,interface};
	efi_protocol_entry*entry=NULL;
	efi_protocol_open_entry*candidate=NULL;
	uintn_t token=*child;
	bool allocated=false;
	efi_status status=efi_protocol_entry_new(domain,&binding,&entry);
	if(status!=EFI_SUCCESS)return status;
	if(!(candidate=mm_slab_alloc_flags(sizeof(*candidate),0))){
		status=EFI_OUT_OF_RESOURCES;
		goto cleanup;
	}
	memzero(candidate,sizeof(*candidate));
	if(!token){
		status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&token);
		if(status!=EFI_SUCCESS)goto cleanup;
		allocated=true;
	}
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(!efi_protocol_live(domain)){
		status=EFI_ABORTED;
		goto unlock;
	}
	status=EFI_INVALID_PARAMETER;
	if(token==parent||!efi_protocol_has_handle_locked(domain,parent)||!efi_protocol_has_handle_locked(domain,agent))goto unlock;
	if(!allocated&&!efi_protocol_has_handle_locked(domain,token))goto unlock;
	if(efi_protocol_interface_retiring_locked(domain,entry->interface)){
		status=EFI_ACCESS_DENIED;
		goto unlock;
	}
	if(efi_protocol_find_locked(domain,token,child_guid))goto unlock;
	efi_protocol_entry*service=efi_protocol_find_locked(domain,parent,parent_guid);
	if(!service){
		status=EFI_UNSUPPORTED;
		goto unlock;
	}
	efi_protocol_open_entry*existing=NULL;
	for(list*l=list_first(service->opens);l;l=list_next(l)){
		container_val(open,l,efi_protocol_open_entry,node);
		if(
			open->info.attrs==EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER&&
			(uintn_t)open->info.agent==agent&&(uintn_t)open->info.controller==token
		)existing=open;
	}
	status=EFI_OUT_OF_RESOURCES;
	if(domain->protocol_count>=EFI_PROTOCOL_LIMIT||domain->protocol_sequence==UINT64_MAX)goto unlock;
	if(entry->path_size>EFI_PROTOCOL_PATH_LIMIT-domain->protocol_path_bytes)goto unlock;
	if(existing){
		if(existing->info.count==UINT32_MAX)goto unlock;
	}else if(domain->protocol_open_count>=EFI_PROTOCOL_OPEN_LIMIT)goto unlock;
	if(emit&&(status=emit(token,context))!=EFI_SUCCESS)goto unlock;
	entry->handle=token;
	entry->owned_handle=allocated;
	entry->sequence=++domain->protocol_sequence;
	efi_protocol_link_locked(domain,entry);
	domain->protocol_count++;
	domain->protocol_path_bytes+=entry->path_size;
	efi_protocol_touch_handle_locked(domain,token,entry->sequence);
	entry=NULL;
	if(existing)existing->info.count++;
	else{
		candidate->info=(efi_open_proto_info){
			.agent=(efi_handle)agent,
			.controller=(efi_handle)token,
			.attrs=EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER,
			.count=1,
		};
		list_obj_add(&service->opens,&candidate->node);
		domain->protocol_open_count++;
		candidate=NULL;
	}
	*child=token;
	efi_protocol_signal_locked(domain,child_guid);
	status=EFI_SUCCESS;
unlock:
	mutex_unlock(&domain->protocol_lock);
cleanup:
	efi_protocol_entry_free(entry);
	mm_slab_free(candidate);
	if(status!=EFI_SUCCESS&&allocated)(void)efi_domain_free_owned(domain,token,1);
	if(status==EFI_SUCCESS)efi_protocol_observers_notify(domain,child_guid);
	return status;
}
