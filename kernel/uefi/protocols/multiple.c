/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"protocol-private.h"

static bool pairs_valid(const efi_protocol_binding*pairs,size_t count){
	if(count>EFI_PROTOCOL_LIMIT||(count&&!pairs))return false;
	for(size_t i=0;i<count;i++)for(size_t j=0;j<i;j++)
		if(!memcmp(&pairs[i].guid,&pairs[j].guid,sizeof(pairs[i].guid)))return false;
	return true;
}

static bool path_installed_locked(efi_domain *domain, const efi_protocol_entry *candidate,
				  uintn_t excluded)
{
	if(!candidate->path_size)return false;
	for(list*l=list_first(domain->protocols);l;l=list_next(l)){
		container_val(entry,l,efi_protocol_entry,node);
		if (entry->handle == excluded)
			continue;
		if(entry->path_size==candidate->path_size&&!memcmp(entry->path,candidate->path,entry->path_size))return true;
	}
	return false;
}

efi_status efi_protocol_install_many_excluding(
	efi_domain *domain, uintn_t *handle, const efi_protocol_binding *pairs,
	size_t count, bool create, bool unique_path, uintn_t excluded,
	efi_protocol_handle_emit emit, void *context)
{
	if(!domain||!handle||!pairs_valid(pairs,count))return EFI_INVALID_PARAMETER;
	efi_protocol_entry**entries=NULL;
	efi_status status=EFI_SUCCESS;
	uintn_t token=*handle;
	bool allocated=false;
	size_t path_bytes=0;
	if(!count){
		if(!efi_protocol_live(domain))return EFI_ABORTED;
		if(emit)return emit(token,context);
		return EFI_SUCCESS;
	}
	if(!(entries=zalloc(count*sizeof(*entries))))return EFI_OUT_OF_RESOURCES;
	for(size_t i=0;i<count;i++){
		if((status=efi_protocol_entry_new(domain,&pairs[i],&entries[i]))!=EFI_SUCCESS)goto cleanup;
		if(entries[i]->path_size>EFI_PROTOCOL_PATH_LIMIT-path_bytes){
			status=EFI_OUT_OF_RESOURCES;
			goto cleanup;
		}
		path_bytes+=entries[i]->path_size;
	}
	if(!token){
		if(!create){
			status=EFI_INVALID_PARAMETER;
			goto cleanup;
		}
		status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&token);
		if(status!=EFI_SUCCESS)goto cleanup;
		allocated=true;
	}
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(!efi_protocol_live(domain)){
		status=EFI_ABORTED;
		goto unlock;
	}
	if(count>EFI_PROTOCOL_LIMIT-domain->protocol_count||count>UINT64_MAX-domain->protocol_sequence||
		path_bytes>EFI_PROTOCOL_PATH_LIMIT-domain->protocol_path_bytes){
		status=EFI_OUT_OF_RESOURCES;
		goto unlock;
	}
	if(create&&!allocated&&!efi_protocol_has_handle_locked(domain,token)){
		status=EFI_INVALID_PARAMETER;
		goto unlock;
	}
	for(size_t i=0;i<count;i++){
		if(efi_protocol_interface_retiring_locked(domain,entries[i]->interface)){
			status=EFI_ACCESS_DENIED;
			goto unlock;
		}
		if(efi_protocol_find_locked(domain,token,&pairs[i].guid)){
			status=EFI_INVALID_PARAMETER;
			goto unlock;
		}
		if (unique_path && path_installed_locked(domain, entries[i], excluded)) {
			status=EFI_ALREADY_STARTED;
			goto unlock;
		}
	}
	if(emit&&(status=emit(token,context))!=EFI_SUCCESS)goto unlock;
	for(size_t i=0;i<count;i++){
		entries[i]->handle=token;
		entries[i]->owned_handle=allocated&&i==0;
		entries[i]->sequence=++domain->protocol_sequence;
		efi_protocol_link_locked(domain,entries[i]);
		entries[i]=NULL;
	}
	domain->protocol_count+=count;
	efi_protocol_touch_handle_locked(domain,token,domain->protocol_sequence);
	domain->protocol_path_bytes+=path_bytes;
	*handle=token;
	for(size_t i=0;i<count;i++)efi_protocol_signal_locked(domain,&pairs[i].guid);
unlock:
	mutex_unlock(&domain->protocol_lock);
cleanup:
	for(size_t i=0;i<count;i++)efi_protocol_entry_free(entries[i]);
	free(entries);
	if(status!=EFI_SUCCESS&&allocated)efi_domain_free_owned(domain,token,1);
	if(status==EFI_SUCCESS)for(size_t i=0;i<count;i++)efi_protocol_observers_notify(domain,&pairs[i].guid);
	return status;
}

efi_status efi_protocol_install_many(
	efi_domain *domain, uintn_t *handle, const efi_protocol_binding *pairs,
	size_t count, bool create, bool unique_path, efi_protocol_handle_emit emit,
	void *context)
{
	return efi_protocol_install_many_excluding(domain, handle, pairs, count,
						    create, unique_path, 0, emit, context);
}

static efi_domain*uninstall_allocation_failure_domain;

void efi_protocol_test_fail_next_uninstall_allocation(efi_domain*domain){
	__atomic_store_n(&uninstall_allocation_failure_domain,domain,__ATOMIC_RELEASE);
}

static void*uninstall_entries_alloc(efi_domain*domain,size_t size){
	efi_domain*expected=domain;
	if(__atomic_compare_exchange_n(
		&uninstall_allocation_failure_domain,&expected,NULL,false,
		__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE
	))return NULL;
	return zalloc(size);
}

efi_status efi_protocol_uninstall_many_guarded(
	efi_domain*domain,uintn_t handle,const efi_protocol_binding*pairs,size_t count,
	uintn_t backing,size_t pages
){
	if(!domain||!pairs_valid(pairs,count)||(backing&&!pages)||(!backing&&pages))
		return EFI_INVALID_PARAMETER;
	efi_protocol_entry**entries=NULL;
	efi_protocol_retired_range*retirement=NULL,*owned_node=NULL;
	efi_status status=EFI_SUCCESS;
	bool owned=false;
	/* Allocate before the lock and lookup so failure cannot follow a match. */
	if(count&&!(entries=uninstall_entries_alloc(
		domain,count*sizeof(*entries)
	)))return EFI_OUT_OF_RESOURCES;
	if((count&&!(owned_node=zalloc(sizeof(*owned_node))))||
		(backing&&!(retirement=zalloc(sizeof(*retirement))))){
		free(owned_node);
		free(entries);
		return EFI_OUT_OF_RESOURCES;
	}
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(!efi_protocol_live(domain)){
		status=EFI_ABORTED;
		goto done;
	}
	if(!efi_protocol_has_handle_locked(domain,handle)){
		status=backing&&efi_protocol_backing_alias_locked(
			domain,backing,pages,NULL,0
		)?EFI_ACCESS_DENIED:EFI_INVALID_PARAMETER;
		goto done;
	}
	if(count&&domain->protocol_sequence==UINT64_MAX){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	for(size_t i=0;i<count;i++){
		entries[i]=efi_protocol_find_locked(domain,handle,&pairs[i].guid);
		if(!entries[i]||entries[i]->interface!=pairs[i].interface){
			status=backing&&efi_protocol_backing_alias_locked(
				domain,backing,pages,entries,i
			)?EFI_ACCESS_DENIED:EFI_NOT_FOUND;
			goto done;
		}
		if(efi_protocol_open_busy_locked(entries[i])){
			status=EFI_ACCESS_DENIED;
			goto done;
		}
	}
	if(backing&&efi_protocol_backing_alias_locked(
		domain,backing,pages,entries,count
	)){
		status=EFI_ACCESS_DENIED;
		goto done;
	}
	if(backing&&efi_protocol_retire_locked(
		domain,retirement,backing,pages
	)!=EFI_SUCCESS){
		status=EFI_ACCESS_DENIED;
		goto done;
	}
	if(backing)retirement=NULL;
	for(size_t i=0;i<count;i++){
		efi_protocol_open_clear_locked(domain,entries[i]);
		efi_protocol_unlink_locked(domain,entries[i]);
		domain->protocol_count--;
		domain->protocol_path_bytes-=entries[i]->path_size;
		owned|=entries[i]->owned_handle;
	}
	efi_protocol_entry*remaining=efi_protocol_find_locked(domain,handle,NULL);
	if(count)efi_protocol_touch_handle_locked(domain,handle,++domain->protocol_sequence);
	if(remaining){
		if(owned)remaining->owned_handle=true;
		owned=false;
	}else efi_protocol_drop_opens_locked(domain,handle);
done:
	mutex_unlock(&domain->protocol_lock);
	free(retirement);
	if(status==EFI_SUCCESS)for(size_t i=0;i<count;i++)efi_protocol_entry_free(entries[i]);
	free(entries);
	if(owned)(void)efi_protocol_free_owned_node(domain,handle,1,owned_node);
	else free(owned_node);
	if(status==EFI_SUCCESS)for(size_t i=0;i<count;i++)efi_protocol_observers_notify(domain,&pairs[i].guid);
	if(status==EFI_SUCCESS)efi_protocol_release_deferred(domain);
	return status;
}

efi_status efi_protocol_uninstall_many(
	efi_domain*domain,uintn_t handle,const efi_protocol_binding*pairs,size_t count
){
	return efi_protocol_uninstall_many_guarded(domain,handle,pairs,count,0,0);
}
