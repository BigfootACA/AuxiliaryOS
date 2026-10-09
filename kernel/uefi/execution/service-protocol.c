/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"

static efi_status locate(efi_execution*image,efi_service_id service,const uint64_t*args){
	efi_domain*domain=image->domain;
	efi_guid guid;
	uintn_t handles[EFI_PROTOCOL_LIMIT];
	size_t count=0;
	bool all=service!=EFI_SVC_LOCATE_PROTOCOL&&args[0]==search_all_handles;
	if(service==EFI_SVC_LOCATE_PROTOCOL){
		uintn_t interface=0;
		if(args[1])return EFI_UNSUPPORTED;
		if(mm_copy_from_user(domain->mm,&guid,args[0],sizeof(guid)))return EFI_INVALID_PARAMETER;
		efi_status status=efi_protocol_first(domain,&guid,&interface);
		if(status!=EFI_SUCCESS)return status;
		return mm_copy_to_user(domain->mm,args[2],&interface,sizeof(interface))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
	}
	if(args[0]!=search_all_handles&&args[0]!=search_by_protocol)return EFI_UNSUPPORTED;
	if(!all&&mm_copy_from_user(domain->mm,&guid,args[1],sizeof(guid)))return EFI_INVALID_PARAMETER;
	count=efi_protocol_handles(domain,all?NULL:&guid,handles,ARRAY_SIZE(handles));
	if(service==EFI_SVC_LOCATE_HANDLE){
		uintn_t capacity=0,size=count*sizeof(uintn_t);
		if(mm_copy_from_user(domain->mm,&capacity,args[3],sizeof(capacity)))return EFI_INVALID_PARAMETER;
		if(mm_copy_to_user(domain->mm,args[3],&size,sizeof(size)))return EFI_INVALID_PARAMETER;
		if(!count)return EFI_NOT_FOUND;
		if(capacity<size)return EFI_BUFFER_TOO_SMALL;
		if(mm_copy_to_user(domain->mm,args[4],handles,size))return EFI_INVALID_PARAMETER;
		return EFI_SUCCESS;
	}
	if(!count)return EFI_NOT_FOUND;
	uintn_t buffer=0,number=count;
	if(efi_domain_allocate_pool(domain,efi_bs_data,count*sizeof(uintn_t),&buffer)!=EFI_SUCCESS)return EFI_OUT_OF_RESOURCES;
	if(mm_copy_to_user(domain->mm,buffer,handles,count*sizeof(uintn_t))||
		mm_copy_to_user(domain->mm,args[3],&number,sizeof(number))||mm_copy_to_user(domain->mm,args[4],&buffer,sizeof(buffer))){
		efi_domain_free_pool(domain,buffer);
		return EFI_INVALID_PARAMETER;
	}
	return EFI_SUCCESS;
}

efi_status efi_service_protocol(efi_execution*image,efi_service_id service,const uint64_t*args){
	efi_domain*domain=image->domain;
	efi_guid guid;
	uintn_t handle=args[0],interface=0;
	switch(service){
		case EFI_SVC_LOCATE_HANDLE:
		case EFI_SVC_LOCATE_HANDLE_BUFFER:
		case EFI_SVC_LOCATE_PROTOCOL:return locate(image,service,args);
		default:break;
	}
	if(mm_copy_from_user(domain->mm,&guid,args[1],sizeof(guid)))return EFI_INVALID_PARAMETER;
	if(service==EFI_SVC_INSTALL_PROTOCOL_INTERFACE){
		if(args[2]!=efi_native_interface||mm_copy_from_user(domain->mm,&handle,args[0],sizeof(handle)))return EFI_INVALID_PARAMETER;
		efi_status status=efi_protocol_install(domain,&handle,&guid,args[3],true);
		if(status!=EFI_SUCCESS)return status;
		if(mm_copy_to_user(domain->mm,args[0],&handle,sizeof(handle))){
			(void)efi_protocol_modify(domain,handle,&guid,args[3],0,true);
			return EFI_INVALID_PARAMETER;
		}
		return EFI_SUCCESS;
	}
	if(service==EFI_SVC_REINSTALL_PROTOCOL_INTERFACE)return efi_protocol_modify(domain,handle,&guid,args[2],args[3],false);
	if(service==EFI_SVC_UNINSTALL_PROTOCOL_INTERFACE)return efi_protocol_modify(domain,handle,&guid,args[2],0,true);
	if(service==EFI_SVC_OPEN_PROTOCOL&&args[5]!=EFI_OPEN_PROTOCOL_GET_PROTOCOL&&args[5]!=EFI_OPEN_PROTOCOL_TEST_PROTOCOL&&
		args[5]!=EFI_OPEN_PROTOCOL_BY_HANDLE_PROTOCOL)return EFI_UNSUPPORTED;
	efi_status status=efi_protocol_lookup(domain,handle,&guid,&interface);
	if(status!=EFI_SUCCESS)return status;
	if(service==EFI_SVC_OPEN_PROTOCOL&&args[5]==EFI_OPEN_PROTOCOL_TEST_PROTOCOL)return EFI_SUCCESS;
	return mm_copy_to_user(domain->mm,args[2],&interface,sizeof(interface))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
}
