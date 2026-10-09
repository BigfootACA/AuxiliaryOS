/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"

#define EFI_EVENT_LIMIT 128U

efi_status efi_service_event(efi_execution*image,unsigned service,const uint64_t*args){
	mm_struct*mm=image->domain->mm;
	if(service==7){
		uintn_t handle;
		if(!args[4])return EFI_INVALID_PARAMETER;
		efi_status status=efi_event_create(image->domain,args[0],args[1],args[2],args[3],&handle);
		if(status!=EFI_SUCCESS)return status;
		if(mm_copy_to_user(mm,args[4],&handle,sizeof(handle))){
			efi_event_close(image->domain,handle);
			return EFI_INVALID_PARAMETER;
		}
		return EFI_SUCCESS;
	}
	if(service==8){
		if(args[1]>UINT32_MAX)return EFI_INVALID_PARAMETER;
		return efi_event_set_timer(image->domain,args[0],args[1],args[2]);
	}
	if(service==9){
		uintn_t*handles;
		uintn_t count=args[0];
		size_t index;
		if(!args[1]||!args[2]||!count||count>EFI_EVENT_LIMIT)return EFI_INVALID_PARAMETER;
		if(!(handles=malloc(count*sizeof(*handles))))return EFI_OUT_OF_RESOURCES;
		if(mm_copy_from_user(mm,handles,args[1],count*sizeof(*handles))){
			free(handles);
			return EFI_INVALID_PARAMETER;
		}
		efi_status status=efi_event_wait(image->domain,handles,count,&index);
		free(handles);
		if(status!=EFI_SUCCESS)return status;
		return mm_copy_to_user(mm,args[2],&index,sizeof(index))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
	}
	if(service==10)return efi_event_signal(image->domain,args[0]);
	if(service==11)return efi_event_close(image->domain,args[0]);
	if(service==12)return efi_event_check(image->domain,args[0]);
	return EFI_UNSUPPORTED;
}
