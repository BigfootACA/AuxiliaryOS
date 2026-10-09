/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"

static bool output_pointer(mm_struct*mm,uintn_t address){
	uintn_t value;
	return address&&!mm_copy_from_user(mm,&value,address,sizeof(value))&&!mm_copy_to_user(mm,address,&value,sizeof(value));
}

efi_status efi_service_event(efi_execution*image,efi_service_id service,const uint64_t*args){
	if(!image||!image->domain||!args)return EFI_INVALID_PARAMETER;
	mm_struct*mm=image->domain->mm;
	if(service==EFI_SVC_CREATE_EVENT||service==EFI_SVC_CREATE_EVENT_EX){
		uintn_t handle;
		uintn_t output=service==EFI_SVC_CREATE_EVENT?args[4]:args[5];
		if(args[0]>UINT32_MAX||!output_pointer(mm,output))return EFI_INVALID_PARAMETER;
		if(service==EFI_SVC_CREATE_EVENT_EX&&args[4]){
			efi_guid group;
			if(mm_copy_from_user(mm,&group,args[4],sizeof(group)))return EFI_INVALID_PARAMETER;
			return EFI_UNSUPPORTED;
		}
		efi_status status=efi_event_create(image->domain,args[0],args[1],args[2],args[3],&handle);
		if(status!=EFI_SUCCESS)return status;
		if(mm_copy_to_user(mm,output,&handle,sizeof(handle))){
			efi_event_close(image->domain,handle);
			return EFI_INVALID_PARAMETER;
		}
		return EFI_SUCCESS;
	}
	if(service==EFI_SVC_SET_TIMER){
		if(args[1]>timer_relative)return EFI_INVALID_PARAMETER;
		return efi_event_set_timer(image->domain,args[0],(efi_timer_delay)args[1],args[2]);
	}
	if(service==EFI_SVC_WAIT_FOR_EVENT){
		if(image->tpl!=TPL_APPLICATION)return EFI_UNSUPPORTED;
		uintn_t*handles;
		uintn_t count=args[0];
		size_t index=SIZE_MAX;
		if(!args[1]||!count||count>EFI_EVENT_LIMIT||!output_pointer(mm,args[2]))return EFI_INVALID_PARAMETER;
		if(!(handles=malloc(count*sizeof(*handles))))return EFI_OUT_OF_RESOURCES;
		if(mm_copy_from_user(mm,handles,args[1],count*sizeof(*handles))){
			free(handles);
			return EFI_INVALID_PARAMETER;
		}
		efi_status status=efi_event_wait(image->domain,handles,count,&index);
		free(handles);
		if(index!=SIZE_MAX){
			uintn_t wire_index=index;
			if(mm_copy_to_user(mm,args[2],&wire_index,sizeof(wire_index)))return EFI_INVALID_PARAMETER;
		}
		return status;
	}
	if(service==EFI_SVC_SIGNAL_EVENT)return efi_event_signal(image->domain,args[0]);
	if(service==EFI_SVC_CLOSE_EVENT)return efi_event_close(image->domain,args[0]);
	if(service==EFI_SVC_CHECK_EVENT)return efi_event_check(image->domain,args[0]);
	return EFI_UNSUPPORTED;
}
