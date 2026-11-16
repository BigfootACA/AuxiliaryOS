/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"protocol-private.h"

efi_status efi_protocol_read_path(efi_domain*domain,uintn_t address,void**path,size_t*size){
	uint8_t*buffer=NULL;
	size_t offset=0,capacity=0;
	efi_status status=EFI_INVALID_PARAMETER;
	if(!domain||!address||!path||!size)return status;
	while(offset<EFI_PATH_MAX_BYTES){
		efi_device_path_protocol node;
		if(address>UINTN_MAX-offset||mm_copy_from_user(domain->mm,&node,address+offset,sizeof(node)))goto done;
		if(node.length<sizeof(node)||node.length>EFI_PATH_MAX_BYTES-offset)goto done;
		size_t end=offset+node.length;
		if(end>capacity){
			size_t next=MAX(end,capacity?MIN(capacity*2,(size_t)EFI_PATH_MAX_BYTES):64);
			uint8_t*grown=realloc(buffer,next);
			if(!grown){
				status=EFI_OUT_OF_RESOURCES;
				goto done;
			}
			buffer=grown;
			capacity=next;
		}
		if(address>UINTN_MAX-offset||node.length>UINTN_MAX-(address+offset))goto done;
		if(mm_copy_from_user(domain->mm,buffer+offset,address+offset,node.length))goto done;
		offset=end;
		if(node.type==DEVICE_PATH_TYPE_END&&node.sub_type==DEVICE_PATH_SUB_TYPE_END){
			size_t validated;
			if(efi_path_validate(buffer,offset,&validated,NULL)||validated!=offset)goto done;
			*path=buffer;
			*size=offset;
			return EFI_SUCCESS;
		}
	}
done:
	free(buffer);
	return status;
}

efi_status efi_protocol_locate_path_excluding(
	efi_domain*domain,const efi_guid*guid,const void*path,size_t size,uintn_t excluded,uintn_t*handle,size_t*matched
){
	size_t validated;
	bool multiple;
	if(!domain||!guid||!handle||!matched||efi_path_validate(path,size,&validated,&multiple)||validated!=size)
		return EFI_INVALID_PARAMETER;
	/* LocateDevicePath starts at the caller's current instance. */
	size_t instance=0;
	const uint8_t*bytes=path;
	while(instance<size){
		efi_device_path_protocol node;
		memcpy(&node,bytes+instance,sizeof(node));
		if(node.type==DEVICE_PATH_TYPE_END)break;
		instance+=node.length;
	}
	efi_status status=EFI_NOT_FOUND;
	size_t best=0;
	uintn_t selected=0;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(!efi_protocol_live(domain)){
		status=EFI_ABORTED;
		goto done;
	}
	for(list*l=list_first(domain->protocols);l;l=list_next(l)){
		container_val(entry,l,efi_protocol_entry,node);
		if(entry->handle==excluded)continue;
		if(!entry->path_size||!efi_protocol_find_locked(domain,entry->handle,guid))continue;
		size_t length=entry->path_size-sizeof(efi_device_path_protocol);
		if(length>instance||length<best)continue;
		bool path_multiple;
		if(efi_path_validate(entry->path,entry->path_size,&validated,&path_multiple)||path_multiple)continue;
		if(memcmp(entry->path,path,length))continue;
		if(!selected||length>best)selected=entry->handle,best=length;
	}
	if(selected){
		*handle=selected;
		*matched=best;
		status=EFI_SUCCESS;
	}
done:
	mutex_unlock(&domain->protocol_lock);
	return status;
}

efi_status efi_protocol_locate_path(
	efi_domain*domain,const efi_guid*guid,const void*path,size_t size,uintn_t*handle,size_t*matched
){
	return efi_protocol_locate_path_excluding(domain,guid,path,size,0,handle,matched);
}
