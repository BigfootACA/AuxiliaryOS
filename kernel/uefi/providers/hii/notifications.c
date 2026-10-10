/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"database-private.h"

static void retire(efi_hii_notify*notify){
	notify->live=false;
	efi_image_unref(notify->image);
	notify->image=NULL;
}

void efi_hii_notifications_image_remove(efi_hii_database*state,efi_image_record*image){
	for(list*l=list_first(state->notifications);l;l=list_next(l)){
		container_val(notify,l,efi_hii_notify,node);
		if(notify->live&&notify->image==image)retire(notify);
	}
}

efi_status efi_hii_notifications_method(efi_provider_call*call,efi_hii_database*state,unsigned method,const uint64_t*args){
	if(method==EFI_HII_UNREGISTER_NOTIFY){
		for(list*l=list_first(state->notifications);l;l=list_next(l)){
			container_val(notify,l,efi_hii_notify,node);
			if(notify->live&&notify->handle==args[1]){
				retire(notify);
				return EFI_SUCCESS;
			}
		}
		return EFI_NOT_FOUND;
	}
	efi_hii_database_notify_type valid=EFI_HII_DATABASE_NOTIFY_NEW_PACK|EFI_HII_DATABASE_NOTIFY_REMOVE_PACK|
		EFI_HII_DATABASE_NOTIFY_EXPORT_PACK|EFI_HII_DATABASE_NOTIFY_ADD_PACK;
	if(!efi_hii_filter_valid(args[1],args[2],true)||!args[3]||!args[4]||(args[4]&~valid)||
		!efi_hii_output(state,args[5],sizeof(uintn_t))||!efi_guest_address_valid(state->domain->mm,args[3]))return EFI_INVALID_PARAMETER;
	if(state->notification_handles>=EFI_HII_DATABASE_HANDLE_LIMIT)return EFI_OUT_OF_RESOURCES;
	efi_hii_notify*notify=zalloc(sizeof(*notify));
	if(!notify)return EFI_OUT_OF_RESOURCES;
	if(args[2]&&mm_copy_from_user(state->domain->mm,&notify->guid,args[2],sizeof(notify->guid))){
		free(notify);
		return EFI_INVALID_PARAMETER;
	}
	notify->image=efi_provider_call_image_get(call,args[3]);
	if(!notify->image){
		free(notify);
		return EFI_ACCESS_DENIED;
	}
	notify->handle=efi_hii_handle_new();
	if(mm_copy_to_user(state->domain->mm,args[5],&notify->handle,sizeof(notify->handle))){
		retire(notify);
		free(notify);
		return EFI_INVALID_PARAMETER;
	}
	notify->type=args[1];
	notify->has_guid=args[2]!=0;
	notify->function=args[3];
	notify->mask=args[4];
	notify->sequence=++state->sequence;
	notify->live=true;
	state->notification_handles++;
	list_obj_add(&state->notifications,&notify->node);
	return EFI_SUCCESS;
}

void efi_hii_operation_release(efi_domain*domain,void*data,void*context){
	(void)data;
	efi_hii_operation*operation=context;
	if(!operation)return;
	if(operation->record&&operation->record->mutation==operation)operation->record->mutation=NULL;
	if(operation->arguments)(void)efi_domain_release_region(domain,operation->arguments);
	while(operation->events){
		efi_hii_package_event*event=operation->events;
		operation->events=event->next;
		free(event->bytes);
		free(event);
	}
	free(operation->exports);
	free(operation->replacement);
	free(operation);
}

static efi_status commit(efi_hii_database*state,efi_hii_operation*operation){
	efi_hii_list*record=operation->record;
	if(!record||!record->live||record->mutation!=operation)return EFI_NOT_FOUND;
	if(operation->method==EFI_HII_REMOVE_LIST){
		state->bytes-=record->size;
		free(record->bytes);
		record->bytes=NULL;
		record->size=0;
		record->live=false;
	}else{
		size_t total=state->bytes-record->size+operation->replacement_size;
		if(total>EFI_HII_DATABASE_BYTES_LIMIT)return EFI_OUT_OF_RESOURCES;
		state->bytes=total;
		free(record->bytes);
		record->bytes=operation->replacement;
		record->size=operation->replacement_size;
		operation->replacement=NULL;
	}
	operation->phase=EFI_HII_OPERATION_FINISH;
	return EFI_SUCCESS;
}

static efi_hii_notify*select_notify(efi_hii_database*state,efi_hii_operation*operation,efi_hii_package_event*event){
	efi_hii_notify*found=NULL;
	for(list*l=list_first(state->notifications);l;l=list_next(l)){
		container_val(notify,l,efi_hii_notify,node);
		if(!notify->live||notify->sequence<=operation->notify_cursor||notify->sequence>operation->notify_limit)continue;
		if(!(notify->mask&event->action)||!efi_hii_package_matches(event->bytes,notify->type,notify->has_guid?&notify->guid:NULL))continue;
		if(!found||notify->sequence<found->sequence)found=notify;
	}
	return found;
}

static efi_status notify_begin(efi_provider_call*call,efi_hii_database*state,efi_hii_operation*operation,efi_hii_notify*notify){
	efi_hii_package_event*event=operation->next;
	size_t size=sizeof(efi_guid)+event->size;
	efi_status status=efi_domain_allocate_region(state->domain,efi_bs_data,size,VM_READ,&operation->arguments);
	if(status!=EFI_SUCCESS)return status;
	uintn_t address=mm_pinned_phys(operation->arguments->memory);
	uint8_t*bytes=(void*)mm_phys_to_virt(address);
	uint8_t type=efi_hii_package_type(event->bytes);
	if(type==EFI_HII_PACKAGE_TYPE_GUID)memcpy(bytes,event->bytes+sizeof(uint32_t),sizeof(efi_guid));
	memcpy(bytes+sizeof(efi_guid),event->bytes,event->size);
	uintn_t args[]={type,type==EFI_HII_PACKAGE_TYPE_GUID?address:0,address+sizeof(efi_guid),event->record->handle,event->action};
	status=efi_provider_call_upcall(call,notify->image,notify->function,args,ARRAY_SIZE(args));
	if(status!=EFI_SUCCESS){
		(void)efi_domain_release_region(state->domain,operation->arguments);
		operation->arguments=NULL;
	}
	return status;
}

efi_status efi_hii_operation_advance(efi_provider_call*call,void*data,void*context,efi_status status){
	(void)status;
	efi_hii_database*state=data;
	efi_hii_operation*operation=context;
	if(operation->arguments){
		status=efi_domain_release_region(state->domain,operation->arguments);
		if(status!=EFI_SUCCESS)return status;
		operation->arguments=NULL;
	}
	while(operation->next){
		efi_hii_package_event*event=operation->next;
		if(operation->phase==EFI_HII_OPERATION_COMMIT&&event->action==EFI_HII_DATABASE_NOTIFY_ADD_PACK){
			status=commit(state,operation);
			if(status!=EFI_SUCCESS)return status;
		}
		if(event->record->live){
			efi_hii_notify*notify=select_notify(state,operation,event);
			if(notify){
				operation->notify_cursor=notify->sequence;
				status=notify_begin(call,state,operation,notify);
				if(status==EFI_ACCESS_DENIED)continue;
				return status;
			}
		}
		operation->next=event->next;
		operation->notify_cursor=0;
	}
	if(operation->phase==EFI_HII_OPERATION_COMMIT)return commit(state,operation);
	if(operation->method==EFI_HII_EXPORT_LISTS)return efi_hii_export_copy(state,operation);
	return EFI_SUCCESS;
}
