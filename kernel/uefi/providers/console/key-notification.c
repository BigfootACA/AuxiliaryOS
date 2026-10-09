/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"console-private.h"
#include"../../domain/notification-call.h"

static bool same_pattern(const efi_key_data*a,const efi_key_data*b){
	return a->key.scan_code==b->key.scan_code&&a->key.unicode_char==b->key.unicode_char&&
		a->state.shift==b->state.shift&&a->state.toggle==b->state.toggle;
}

static bool matches_key(const efi_key_data*pattern,const efi_key_data*key){
	if(pattern->key.scan_code!=key->key.scan_code||pattern->key.unicode_char!=key->key.unicode_char)return false;
	if(pattern->state.shift&&pattern->state.shift!=key->state.shift)return false;
	if(pattern->state.toggle&&pattern->state.toggle!=key->state.toggle)return false;
	return true;
}

static efi_image_record*callback_image(efi_domain*domain,uintn_t function){
	efi_image_record*image=efi_image_code_owner_get(domain,function);
	if(image)return image;
	task*owner=task_current();
	if(!owner||!owner->exec_binding||owner->exec_binding->ops!=&efi_execution_ops)return NULL;
	efi_execution*execution=container_of(owner->exec_binding,efi_execution,binding);
	if(execution->domain!=domain)return NULL;
	return efi_image_ref(execution->current);
}

efi_status efi_console_register_key(efi_console_device*device,const uint64_t*args){
	efi_domain*domain=device->state->domain;
	efi_key_data pattern;
	if(!args[1]||!args[2]||(args[2]&3)||!efi_service_protocol_output(domain->mm,args[3],sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,&pattern,args[1],sizeof(pattern))||!efi_guest_address_valid(domain->mm,args[2]))return EFI_INVALID_PARAMETER;
	efi_image_record*image=callback_image(domain,args[2]);
	if(!image)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&device->notify_lock);
	for(list*l=list_first(device->key_notifications);l;l=list_next(l)){
		container_val(registration,l,efi_console_key_notification,node);
		if(!registration->registered||registration->function!=args[2]||!same_pattern(&registration->pattern,&pattern))continue;
		efi_status status=mm_copy_to_user(domain->mm,args[3],&registration->handle,sizeof(registration->handle))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
		mutex_unlock(&device->notify_lock);
		efi_image_unref(image);
		return status;
	}
	if(device->notification_count>=EFI_CONSOLE_NOTIFY_LIMIT){
		mutex_unlock(&device->notify_lock);
		efi_image_unref(image);
		return EFI_OUT_OF_RESOURCES;
	}
	efi_console_key_notification*registration=zalloc(sizeof(*registration));
	if(!registration){
		mutex_unlock(&device->notify_lock);
		efi_image_unref(image);
		return EFI_OUT_OF_RESOURCES;
	}
	efi_status status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&registration->handle);
	if(status!=EFI_SUCCESS)goto fail;
	registration->function=args[2];
	registration->pattern=pattern;
	registration->image=image;
	registration->registered=true;
	if(mm_copy_to_user(domain->mm,args[3],&registration->handle,sizeof(registration->handle))){
		status=EFI_INVALID_PARAMETER;
		(void)efi_domain_free_owned(domain,registration->handle,1);
		goto fail;
	}
	list_obj_add(&device->key_notifications,&registration->node);
	device->notification_count++;
	mutex_unlock(&device->notify_lock);
	return EFI_SUCCESS;
fail:
	free(registration);
	mutex_unlock(&device->notify_lock);
	efi_image_unref(image);
	return status;
}

efi_status efi_console_unregister_key(efi_console_device*device,uintn_t handle){
	if(!handle)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&device->notify_lock);
	efi_status status=EFI_INVALID_PARAMETER;
	for(list*l=list_first(device->key_notifications);l;l=list_next(l)){
		container_val(registration,l,efi_console_key_notification,node);
		if(registration->handle!=handle||!registration->registered)continue;
		registration->registered=false;
		efi_notification_call_cancel(device->state->domain,registration->handle);
		efi_image_unref(registration->image);
		registration->image=NULL;
		device->notification_count--;
		status=EFI_SUCCESS;
		break;
	}
	mutex_unlock(&device->notify_lock);
	return status;
}

void efi_console_notify_key(efi_console_device*device,const efi_key_data*key){
	mutex_lock_uninterruptible(&device->notify_lock);
	for(list*l=list_first(device->key_notifications);l;l=list_next(l)){
		container_val(registration,l,efi_console_key_notification,node);
		if(!registration->registered||!matches_key(&registration->pattern,key))continue;
		efi_status status=efi_notification_call_queue(
			device->state->domain,registration->image,0,registration->function,TPL_CALLBACK,
			registration->handle,key,sizeof(*key)
		);
		if(status!=EFI_SUCCESS)__atomic_store_n(&device->input_error,true,__ATOMIC_RELEASE);
	}
	mutex_unlock(&device->notify_lock);
}

void efi_console_notifications_clear(efi_console_device*device){
	mutex_lock_uninterruptible(&device->notify_lock);
	while(device->key_notifications){
		container_val(registration,list_first(device->key_notifications),efi_console_key_notification,node);
		list_obj_strip(&device->key_notifications,&registration->node);
		efi_notification_call_cancel(device->state->domain,registration->handle);
		efi_image_unref(registration->image);
		(void)efi_domain_free_owned(device->state->domain,registration->handle,1);
		free(registration);
	}
	device->notification_count=0;
	mutex_unlock(&device->notify_lock);
}
