/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"protocol-private.h"

void efi_protocol_open_clear_locked(efi_domain*domain,efi_protocol_entry*entry){
	list*l;
	while((l=list_first(entry->opens))){
		container_val(open,l,efi_protocol_open_entry,node);
		list_obj_strip(&entry->opens,&open->node);
		domain->protocol_open_count--;
		mm_slab_free(open);
	}
}

bool efi_protocol_open_busy_locked(efi_protocol_entry*entry){
	for(list*l=list_first(entry->opens);l;l=list_next(l)){
		container_val(open,l,efi_protocol_open_entry,node);
		if(open->info.attrs&(EFI_OPEN_PROTOCOL_BY_DRIVER|EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER|EFI_OPEN_PROTOCOL_EXCLUSIVE))return true;
	}
	return false;
}

void efi_protocol_drop_opens_locked(efi_domain*domain,uintn_t handle){
	for(list*l=list_first(domain->protocols);l;l=list_next(l)){
		container_val(entry,l,efi_protocol_entry,node);
		list*next;
		for(list*n=list_first(entry->opens);n;n=next){
			next=list_next(n);
			container_val(open,n,efi_protocol_open_entry,node);
			if(handle&&(uintn_t)open->info.agent!=handle&&(uintn_t)open->info.controller!=handle)continue;
			list_obj_strip(&entry->opens,&open->node);
			domain->protocol_open_count--;
			mm_slab_free(open);
		}
	}
}

static bool mode_valid(efi_protocol_open_mode mode){
	switch(mode){
		case EFI_PROTOCOL_OPEN_HANDLE:case EFI_PROTOCOL_OPEN_GET:case EFI_PROTOCOL_OPEN_TEST:
		case EFI_PROTOCOL_OPEN_CHILD:case EFI_PROTOCOL_OPEN_DRIVER:
		case EFI_PROTOCOL_OPEN_EXCLUSIVE:case EFI_PROTOCOL_OPEN_DRIVER_EXCLUSIVE:return true;
		default:return false;
	}
}

efi_status efi_protocol_open(
	efi_domain*domain,uintn_t handle,const efi_guid*guid,uintn_t agent,uintn_t controller,uint32_t attributes,
	efi_protocol_interface_emit emit,void*context
){
	efi_protocol_open_mode mode=(efi_protocol_open_mode)attributes;
	if(!domain||!guid||!mode_valid(mode)||(mode!=EFI_PROTOCOL_OPEN_TEST&&!emit))return EFI_INVALID_PARAMETER;
	efi_protocol_open_entry*candidate=NULL;
	if(agent){
		if(!(candidate=mm_slab_alloc_flags(sizeof(*candidate),0)))return EFI_OUT_OF_RESOURCES;
		memzero(candidate,sizeof(*candidate));
	}
	efi_status status=EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(!efi_protocol_live(domain)){
		status=EFI_ABORTED;
		goto done;
	}
	if(!efi_protocol_has_handle_locked(domain,handle))goto done;
	if(mode==EFI_PROTOCOL_OPEN_CHILD||mode==EFI_PROTOCOL_OPEN_DRIVER||mode==EFI_PROTOCOL_OPEN_DRIVER_EXCLUSIVE){
		if(!efi_protocol_has_handle_locked(domain,agent)||!efi_protocol_has_handle_locked(domain,controller))goto done;
		if(mode==EFI_PROTOCOL_OPEN_CHILD&&controller==handle)goto done;
	}else if(mode==EFI_PROTOCOL_OPEN_EXCLUSIVE&&!efi_protocol_has_handle_locked(domain,agent))goto done;
	efi_protocol_entry*entry=efi_protocol_find_locked(domain,handle,guid);
	if(!entry){
		status=EFI_UNSUPPORTED;
		if(mode!=EFI_PROTOCOL_OPEN_TEST&&emit(0,context)!=EFI_SUCCESS)status=EFI_INVALID_PARAMETER;
		goto done;
	}
	bool driver=false,exclusive=false;
	efi_protocol_open_entry*existing=NULL;
	for(list*l=list_first(entry->opens);l;l=list_next(l)){
		container_val(open,l,efi_protocol_open_entry,node);
		if(open->info.attrs&EFI_OPEN_PROTOCOL_BY_DRIVER){
			driver=true;
			if(open->info.attrs==attributes&&(uintn_t)open->info.agent==agent){
				status=EFI_ALREADY_STARTED;
				if(emit(entry->interface,context)!=EFI_SUCCESS)status=EFI_INVALID_PARAMETER;
				goto done;
			}
		}
		if(open->info.attrs&EFI_OPEN_PROTOCOL_EXCLUSIVE)exclusive=true;
		else if(open->info.attrs==attributes&&(uintn_t)open->info.agent==agent&&(uintn_t)open->info.controller==controller)existing=open;
	}
	if(mode==EFI_PROTOCOL_OPEN_DRIVER||mode==EFI_PROTOCOL_OPEN_EXCLUSIVE||mode==EFI_PROTOCOL_OPEN_DRIVER_EXCLUSIVE){
		/* DriverBinding supplies the later Disconnect/Stop continuation here. */
		if(exclusive||driver){
			status=EFI_ACCESS_DENIED;
			goto done;
		}
	}
	if(existing&&existing->info.count==UINT32_MAX){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	if(agent&&!existing&&domain->protocol_open_count>=EFI_PROTOCOL_OPEN_LIMIT){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	status=EFI_SUCCESS;
	if(mode!=EFI_PROTOCOL_OPEN_TEST)status=emit(entry->interface,context);
	if(status!=EFI_SUCCESS||!agent)goto done;
	if(existing)existing->info.count++;
	else{
		candidate->info=(efi_open_proto_info){
			.agent=(efi_handle)agent,
			.controller=(efi_handle)controller,
			.attrs=attributes,
			.count=1,
		};
		list_obj_add(&entry->opens,&candidate->node);
		domain->protocol_open_count++;
		candidate=NULL;
	}
done:
	mutex_unlock(&domain->protocol_lock);
	mm_slab_free(candidate);
	return status;
}

efi_status efi_protocol_close(efi_domain*domain,uintn_t handle,const efi_guid*guid,uintn_t agent,uintn_t controller){
	if(!domain||!guid)return EFI_INVALID_PARAMETER;
	efi_status status=EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(!efi_protocol_live(domain)){
		status=EFI_ABORTED;
		goto done;
	}
	if(!efi_protocol_has_handle_locked(domain,handle)||!efi_protocol_has_handle_locked(domain,agent))goto done;
	if(controller&&!efi_protocol_has_handle_locked(domain,controller))goto done;
	efi_protocol_entry*entry=efi_protocol_find_locked(domain,handle,guid);
	status=EFI_NOT_FOUND;
	if(!entry)goto done;
	list*next;
	for(list*l=list_first(entry->opens);l;l=next){
		next=list_next(l);
		container_val(open,l,efi_protocol_open_entry,node);
		if((uintn_t)open->info.agent!=agent||(uintn_t)open->info.controller!=controller)continue;
		list_obj_strip(&entry->opens,&open->node);
		domain->protocol_open_count--;
		mm_slab_free(open);
		status=EFI_SUCCESS;
	}
done:
	mutex_unlock(&domain->protocol_lock);
	return status;
}

efi_status efi_protocol_open_information(
	efi_domain*domain,uintn_t handle,const efi_guid*guid,efi_open_proto_info*entries,size_t capacity,size_t*count
){
	if(!domain||!guid||!count||(capacity&&!entries))return EFI_INVALID_PARAMETER;
	efi_status status=EFI_NOT_FOUND;
	size_t total=0;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(!efi_protocol_live(domain)){
		status=EFI_ABORTED;
		goto done;
	}
	efi_protocol_entry*entry=efi_protocol_find_locked(domain,handle,guid);
	if(!entry)goto done;
	for(list*l=list_first(entry->opens);l;l=list_next(l)){
		container_val(open,l,efi_protocol_open_entry,node);
		if(total<capacity)entries[total]=open->info;
		total++;
	}
	status=total>capacity?EFI_BUFFER_TOO_SMALL:EFI_SUCCESS;
done:
	*count=total;
	mutex_unlock(&domain->protocol_lock);
	return status;
}
