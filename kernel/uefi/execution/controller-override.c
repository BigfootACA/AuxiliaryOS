/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"controller-private.h"

static bool override_unchanged(efi_controller_operation*operation,const efi_guid*guid){
	efi_protocol_view current;
	return efi_protocol_view_get(operation->domain,operation->override_view.handle,guid,&current)==EFI_SUCCESS&&
		current.interface==operation->override_view.interface&&current.sequence==operation->override_view.sequence;
}

static efi_status override_call(
	efi_execution*image,task*owner,cpu_context*context,efi_controller_operation*operation,const uintn_t*args
){
	efi_image_record*record=efi_image_code_owner_get(image->domain,operation->override_function);
	if(!record)record=efi_image_ref(image->current);
	if(!record)return EFI_INVALID_PARAMETER;
	efi_status status=efi_guest_upcall_begin(
		image,owner,context,record,operation->override_function,args,&efi_controller_call_ops,operation
	);
	efi_image_unref(record);
	return status;
}

static void rank_image(efi_controller_operation*operation,uintn_t handle,efi_driver_precedence precedence,size_t rank){
	for(size_t i=0;i<operation->candidate_count;i++){
		efi_binding_candidate*candidate=&operation->candidates[i];
		if(candidate->handle!=handle&&(uintn_t)candidate->binding.image!=handle)continue;
		if(candidate->precedence<=precedence)continue;
		candidate->precedence=precedence;
		candidate->priority=rank;
	}
}

static efi_status next_override(
	efi_execution*image,task*owner,cpu_context*context,efi_controller_operation*operation,bool platform,bool*pending
){
	uintn_t handle=0;
	const efi_guid*guid=platform?&gEfiPlatformDriverOverrideProtocolGuid:&gEfiBusSpecificDriverOverrideProtocolGuid;
	if(!override_unchanged(operation,guid))return EFI_ABORTED;
	if(operation->last==EFI_NOT_FOUND)
		return EFI_SUCCESS;
	if(operation->last&MAX_BIT)
		return operation->last;
	if(mm_copy_from_user(image->domain->mm,&handle,operation->parameters,sizeof(handle)))return EFI_INVALID_PARAMETER;
	if(operation->override_count>=EFI_PROTOCOL_LIMIT)return EFI_DEVICE_ERROR;
	for(size_t index=0;index<operation->override_count;index++){
		if(operation->override_handles[index]==handle)
			return EFI_DEVICE_ERROR;
	}
	operation->override_handles[operation->override_count] = handle;
	rank_image(operation,handle,platform?EFI_DRIVER_PLATFORM:EFI_DRIVER_BUS,operation->override_count++);
	uintn_t controller=operation->jobs[operation->job_index].controller;
	uintn_t args[]={operation->override_interface,platform?controller:operation->parameters,platform?operation->parameters:0,0};
	efi_status status=override_call(image,owner,context,operation,args);
	*pending=status==EFI_SUCCESS;
	return status;
}

static efi_status begin_override(
	efi_execution*image,task*owner,cpu_context*context,efi_controller_operation*operation,bool platform,bool*pending
){
	uintn_t function=0;
	efi_protocol_view view;
	efi_status status;
	const efi_guid*guid=platform?&gEfiPlatformDriverOverrideProtocolGuid:&gEfiBusSpecificDriverOverrideProtocolGuid;
	if(platform)status=efi_protocol_view_first(image->domain,guid,&view);
	else status=efi_protocol_view_get(
		image->domain,operation->jobs[operation->job_index].controller,guid,&view
	);
	if(status!=EFI_SUCCESS||!view.interface)return EFI_SUCCESS;
	operation->override_view=view;
	if(mm_copy_from_user(image->domain->mm,&function,view.interface,sizeof(function)))return EFI_INVALID_PARAMETER;
	if(!override_unchanged(operation,guid))return EFI_ABORTED;
	operation->override_interface=view.interface;
	operation->override_function=function;
	operation->override_count=0;
	uintn_t initial=0,controller=operation->jobs[operation->job_index].controller;
	if(mm_copy_to_user(image->domain->mm,operation->parameters,&initial,sizeof(initial)))return EFI_INVALID_PARAMETER;
	uintn_t args[]={view.interface,platform?controller:operation->parameters,platform?operation->parameters:0,0};
	status=override_call(image,owner,context,operation,args);
	*pending=status==EFI_SUCCESS;
	return status;
}

static efi_status begin_family(
	efi_execution*image,task*owner,cpu_context*context,efi_controller_operation*operation,bool*pending
){
	while(operation->override_index<operation->candidate_count){
		efi_binding_candidate*candidate=&operation->candidates[operation->override_index];
		if(candidate->precedence<EFI_DRIVER_FAMILY){
			operation->override_index++;
			continue;
		}
		efi_protocol_view view;
		efi_status status=efi_protocol_view_get(image->domain,(uintn_t)candidate->binding.image,&gEfiDriverFamilyOverrideProtocolGuid,&view);
		if(status!=EFI_SUCCESS)status=efi_protocol_view_get(image->domain,candidate->handle,&gEfiDriverFamilyOverrideProtocolGuid,&view);
		if(status!=EFI_SUCCESS||!view.interface){
			operation->override_index++;
			continue;
		}
		operation->override_view=view;
		if(mm_copy_from_user(image->domain->mm,&operation->override_function,view.interface,sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
		if(!override_unchanged(operation,&gEfiDriverFamilyOverrideProtocolGuid))return EFI_ABORTED;
		operation->override_interface=view.interface;
		uintn_t args[]={view.interface,0,0,0};
		operation->override_phase=EFI_OVERRIDE_FAMILY_RETURN;
		status=override_call(image,owner,context,operation,args);
		*pending=status==EFI_SUCCESS;
		return status;
	}
	operation->override_phase=EFI_OVERRIDE_BUS_BEGIN;
	return EFI_SUCCESS;
}

efi_status efi_controller_override_advance(efi_execution*image,task*owner,cpu_context*context,efi_controller_operation*operation,bool*pending){
	*pending=false;
	for(;;){
		if(operation->override_phase!=EFI_OVERRIDE_DONE){
			efi_status identity=efi_controller_job_identity_check(operation);
			if(identity!=EFI_SUCCESS)return identity;
		}
		efi_status status=EFI_SUCCESS;
		switch(operation->override_phase){
			case EFI_OVERRIDE_BEGIN:
				operation->override_phase=EFI_OVERRIDE_PLATFORM_RETURN;
				status=begin_override(image,owner,context,operation,true,pending);
				if(*pending||status!=EFI_SUCCESS)return status;
				operation->override_phase=EFI_OVERRIDE_FAMILY_NEXT;
				operation->override_index=0;
				break;
			case EFI_OVERRIDE_PLATFORM_RETURN:
				status=next_override(image,owner,context,operation,true,pending);
				if(*pending||status!=EFI_SUCCESS)return status;
				operation->override_phase=EFI_OVERRIDE_FAMILY_NEXT;
				operation->override_index=0;
				break;
			case EFI_OVERRIDE_FAMILY_NEXT:
				status=begin_family(image,owner,context,operation,pending);
				if(*pending||status!=EFI_SUCCESS)return status;
				break;
			case EFI_OVERRIDE_FAMILY_RETURN:{
				if(!override_unchanged(operation,&gEfiDriverFamilyOverrideProtocolGuid))return EFI_ABORTED;
				efi_binding_candidate*candidate=&operation->candidates[operation->override_index++];
				candidate->precedence=EFI_DRIVER_FAMILY;
				candidate->family_version=(uint32_t)operation->last;
				candidate->priority=0;
				operation->override_phase=EFI_OVERRIDE_FAMILY_NEXT;
				break;
			}
			case EFI_OVERRIDE_BUS_BEGIN:
				operation->override_phase=EFI_OVERRIDE_BUS_RETURN;
				status=begin_override(image,owner,context,operation,false,pending);
				if(*pending||status!=EFI_SUCCESS)return status;
				operation->override_phase=EFI_OVERRIDE_DONE;
				break;
			case EFI_OVERRIDE_BUS_RETURN:
				status=next_override(image,owner,context,operation,false,pending);
				if(*pending||status!=EFI_SUCCESS)return status;
				operation->override_phase=EFI_OVERRIDE_DONE;
				break;
			case EFI_OVERRIDE_DONE:
				efi_controller_candidates_sort(operation);
				return EFI_SUCCESS;
		}
	}
}
