/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"protocol-private.h"

bool efi_protocol_handle_valid(efi_domain*domain,uintn_t handle){
	if(!domain)return false;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	bool valid=efi_protocol_live(domain)&&efi_protocol_has_handle_locked(domain,handle);
	mutex_unlock(&domain->protocol_lock);
	return valid;
}

efi_status efi_protocol_handle_identity_get(
	efi_domain*domain,uintn_t handle,efi_guid*guid,efi_protocol_view*view
){
	if(!domain||!handle||!guid||!view)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	efi_status status=EFI_NOT_FOUND;
	if(efi_protocol_live(domain)){
		efi_protocol_entry*entry=efi_protocol_find_locked(domain,handle,NULL);
		if(entry){
			*guid=entry->guid;
			*view=(efi_protocol_view){entry->handle,entry->interface,entry->sequence};
			status=EFI_SUCCESS;
		}else status=EFI_NOT_FOUND;
	}
	mutex_unlock(&domain->protocol_lock);
	return status;
}

uint64_t efi_protocol_sequence_get(efi_domain*domain){
	mutex_lock_uninterruptible(&domain->protocol_lock);
	uint64_t sequence=domain->protocol_sequence;
	mutex_unlock(&domain->protocol_lock);
	return sequence;
}

static bool append_handle(uintn_t*handles,size_t capacity,size_t*count,uintn_t handle){
	for(size_t i=0;i<MIN(*count,capacity);i++)if(handles[i]==handle)return true;
	if(*count>=capacity)return false;
	handles[(*count)++]=handle;
	return true;
}

size_t efi_protocol_handles_after(efi_domain*domain,uint64_t sequence,uintn_t*handles,size_t capacity){
	size_t count=0;
	if(!domain||!handles||!capacity)return 0;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(efi_protocol_live(domain))for(list*l=list_first(domain->protocols);l;l=list_next(l)){
		container_val(entry,l,efi_protocol_entry,node);
		if(entry->handle_sequence<=sequence)continue;
		if(!append_handle(handles,capacity,&count,entry->handle))break;
	}
	mutex_unlock(&domain->protocol_lock);
	return count;
}

efi_status efi_protocol_controller_handles(
	efi_domain*domain,uintn_t controller,uintn_t agent,efi_controller_relation relation,
	uintn_t*handles,size_t capacity,size_t*count
){
	if(!domain||!count||(capacity&&!handles))return EFI_INVALID_PARAMETER;
	if(relation!=EFI_CONTROLLER_DRIVERS&&relation!=EFI_CONTROLLER_CHILDREN)return EFI_INVALID_PARAMETER;
	uintn_t*seen=NULL;
	size_t limit=0;
	size_t used=0;
	efi_status status=EFI_SUCCESS;
	*count=0;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(!efi_protocol_live(domain))status=EFI_ABORTED;
	else if(!efi_protocol_has_handle_locked(domain,controller))status=EFI_INVALID_PARAMETER;
	else{
		uint32_t attributes=relation==EFI_CONTROLLER_DRIVERS?EFI_OPEN_PROTOCOL_BY_DRIVER:EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER;
		for(list*l=list_first(domain->protocols);l;l=list_next(l)){
			container_val(entry,l,efi_protocol_entry,node);
			if(entry->handle!=controller)continue;
			for(list*n=list_first(entry->opens);n;n=list_next(n)){
				container_val(open,n,efi_protocol_open_entry,node);
				if((open->info.attrs&attributes)&&(!agent||(uintn_t)open->info.agent==agent))limit++;
			}
		}
		if(limit&&!(seen=mm_slab_alloc_flags(limit*sizeof(*seen),0))){
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
	}
	if(status!=EFI_SUCCESS)goto done;
	for(list*l=list_first(domain->protocols);l;l=list_next(l)){
		container_val(entry,l,efi_protocol_entry,node);
		if(entry->handle!=controller)continue;
		for(list*n=list_first(entry->opens);n;n=list_next(n)){
			container_val(open,n,efi_protocol_open_entry,node);
			uintn_t driver=(uintn_t)open->info.agent,child=(uintn_t)open->info.controller,handle;
			if(agent&&driver!=agent)continue;
			switch(relation){
				case EFI_CONTROLLER_DRIVERS:
					if(!(open->info.attrs&EFI_OPEN_PROTOCOL_BY_DRIVER))continue;
					handle=driver;
					break;
				case EFI_CONTROLLER_CHILDREN:
					if(!(open->info.attrs&EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER))continue;
					handle=child;
					break;
				default:status=EFI_INVALID_PARAMETER;goto done;
			}
			if(!append_handle(seen,limit,&used,handle)){
				status=EFI_OUT_OF_RESOURCES;
				goto done;
			}
		}
	}
done:
	if(status==EFI_SUCCESS){
		*count=used;
		if(used>capacity)status=EFI_BUFFER_TOO_SMALL;
		else if(used)memcpy(handles,seen,used*sizeof(*handles));
	}
	mutex_unlock(&domain->protocol_lock);
	mm_slab_free(seen);
	return status;
}

efi_status efi_protocol_exclusive_drivers(
	efi_domain*domain,uintn_t handle,const efi_guid*guid,uintn_t*drivers,size_t capacity,size_t*count
){
	if(!domain||!guid||!count||(capacity&&!drivers))return EFI_INVALID_PARAMETER;
	uintn_t*seen=NULL;
	size_t limit=0;
	size_t used=0;
	efi_status status=EFI_SUCCESS;
	*count=0;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(!efi_protocol_live(domain))status=EFI_ABORTED;
	else{
		efi_protocol_entry*entry=efi_protocol_find_locked(domain,handle,guid);
		if(!entry){
			status=EFI_UNSUPPORTED;
			goto done;
		}
		for(list*l=list_first(entry->opens);l;l=list_next(l)){
			container_val(open,l,efi_protocol_open_entry,node);
			if(open->info.attrs&EFI_OPEN_PROTOCOL_EXCLUSIVE){
				status=EFI_ACCESS_DENIED;
				goto done;
			}
			if(open->info.attrs&EFI_OPEN_PROTOCOL_BY_DRIVER)limit++;
		}
		if(limit&&!(seen=mm_slab_alloc_flags(limit*sizeof(*seen),0))){
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
		for(list*l=list_first(entry->opens);l;l=list_next(l)){
			container_val(open,l,efi_protocol_open_entry,node);
			if(!(open->info.attrs&EFI_OPEN_PROTOCOL_BY_DRIVER))continue;
			if(!append_handle(seen,limit,&used,(uintn_t)open->info.agent)){
				status=EFI_OUT_OF_RESOURCES;
				goto done;
			}
		}
	}
done:
	if(status==EFI_SUCCESS){
		*count=used;
		if(used>capacity)status=EFI_BUFFER_TOO_SMALL;
		else if(used)memcpy(drivers,seen,used*sizeof(*drivers));
	}
	mutex_unlock(&domain->protocol_lock);
	mm_slab_free(seen);
	return status;
}
