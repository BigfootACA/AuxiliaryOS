/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include"loadfile2-source.h"

efi_status efi_service_protocol_path(efi_execution*image,const uint64_t*args){
	mm_struct*mm=image->domain->mm;
	efi_guid guid;
	uintn_t address,handle=0;
	void*path=NULL;
	size_t size=0,matched=0;
	if(!efi_service_protocol_output(mm,args[1],sizeof(address))||!efi_service_protocol_output(mm,args[2],sizeof(handle)))
		return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(mm,&guid,args[0],sizeof(guid))||mm_copy_from_user(mm,&address,args[1],sizeof(address)))return EFI_INVALID_PARAMETER;
	efi_status status=efi_protocol_read_path(image->domain,address,&path,&size);
	if(status==EFI_SUCCESS)status=efi_protocol_locate_path_excluding(image->domain,&guid,path,size,
		efi_initrd_excluded_handle(image->domain,image->owner),&handle,&matched);
	if(status==EFI_SUCCESS){
		address+=matched;
		if(mm_copy_to_user(mm,args[1],&address,sizeof(address))||mm_copy_to_user(mm,args[2],&handle,sizeof(handle)))status=EFI_INVALID_PARAMETER;
	}
	free(path);
	return status;
}
