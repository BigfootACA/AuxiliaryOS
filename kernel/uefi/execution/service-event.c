/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include"service-delay.h"
#if defined(HAVE_cpu_context_aarch64)
#include"boot-exit-private.h"
#endif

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
		if(service==EFI_SVC_CREATE_EVENT_EX&&(args[0]==EVT_SIGNAL_EXIT_BOOT_SERVICES||args[0]==EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE))
			return EFI_INVALID_PARAMETER;
		efi_guid group,*selected=NULL;
		if(service==EFI_SVC_CREATE_EVENT_EX&&args[4]){
			if(mm_copy_from_user(mm,&group,args[4],sizeof(group)))return EFI_INVALID_PARAMETER;
			selected=&group;
		}
		efi_status status=efi_event_create_ex(image->domain,args[0],args[1],args[2],args[3],selected,&handle);
		if(status!=EFI_SUCCESS)return status;
		efi_event_creator(image->domain,handle,image->kind==EFI_EXECUTION_DISPATCHER?0:(uintn_t)image);
		if(image->current)efi_event_image(image->domain,handle,image->current);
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
		if(!args[1]||!count||count>EFI_EVENT_LIMIT||!output_pointer(mm,args[2]))return EFI_INVALID_PARAMETER;
		if(!(handles=malloc(count*sizeof(*handles))))return EFI_OUT_OF_RESOURCES;
		if(mm_copy_from_user(mm,handles,args[1],count*sizeof(*handles))){
			free(handles);
			return EFI_INVALID_PARAMETER;
		}
		image->continuation=(efi_event_continuation){
			.type=EFI_EVENT_CONTINUE_WAIT,
			.cursor={.index=SIZE_MAX},
			.handles=handles,
			.count=count,
			.index_address=args[2],
		};
		efi_status status=EFI_NOT_READY;
		efi_service_event_continue(image,&status);
		return status;
	}
	if(service==EFI_SVC_SIGNAL_EVENT)return efi_event_signal(image->domain,args[0]);
	if(service==EFI_SVC_CLOSE_EVENT)return efi_event_close(image->domain,args[0]);
	if(service==EFI_SVC_CHECK_EVENT){
		efi_event_wait_cursor cursor={.index=SIZE_MAX};
		efi_status status=efi_event_check_call(image->domain,args[0],(uintn_t)image,&cursor);
		if(cursor.notified)image->continuation=(efi_event_continuation){
			.type=EFI_EVENT_CONTINUE_CHECK,
			.cursor=cursor,
			.handle=args[0],
		};
		return status;
	}
	return EFI_UNSUPPORTED;
}

bool efi_service_event_continue(efi_execution*image,efi_status*status){
	efi_event_continuation*call=&image->continuation;
	if(call->type==EFI_EVENT_CONTINUE_DELAY){
		if(!efi_service_delay_continue(image,status))return false;
	}else if(call->type==EFI_EVENT_CONTINUE_BOOT_EXIT){
#if defined(HAVE_cpu_context_aarch64)
		if(!efi_service_boot_exit_continue(image,status))return false;
#else
		*status=EFI_UNSUPPORTED;
#endif
	}
	else if(call->type==EFI_EVENT_CONTINUE_CHECK){
		if(efi_event_check_pending(image->domain,&call->cursor))return false;
		*status=efi_event_check_finish(image->domain,call->handle);
	}else if(call->type==EFI_EVENT_CONTINUE_WAIT){
		*status=efi_event_wait_continue(image->domain,call->handles,call->count,(uintn_t)image,&call->cursor);
		if(*status==EFI_NOT_READY)return false;
		if(call->cursor.index!=SIZE_MAX){
			uintn_t index=call->cursor.index;
			if(mm_copy_to_user(image->domain->mm,call->index_address,&index,sizeof(index)))*status=EFI_INVALID_PARAMETER;
		}
	}else return false;
	free(call->handles);
	memzero(call,sizeof(*call));
	return true;
}
