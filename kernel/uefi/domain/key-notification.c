/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"key-notification.h"
#include"notification-call.h"
#include"../execution/execution-private.h"

#define EFI_KEY_NOTIFICATION_LIMIT 64U

typedef struct efi_key_notification{
	list node;
	uintn_t handle;
	uintn_t function;
	efi_image_record*image;
	efi_key_data pattern;
	bool registered;
}efi_key_notification;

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

void efi_key_notifications_init(efi_key_notifications*notifications,efi_domain*domain){
	memzero(notifications,sizeof(*notifications));
	notifications->domain=domain;
	mutex_init(&notifications->lock,"efi-key-notifications");
}

efi_status efi_key_notifications_register(efi_key_notifications*notifications,const uint64_t*args){
	efi_domain*domain=notifications->domain;
	efi_key_data pattern;
	if(!args[1]||!args[2]||(args[2]&3)||!efi_service_protocol_output(domain->mm,args[3],sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,&pattern,args[1],sizeof(pattern))||!efi_guest_address_valid(domain->mm,args[2]))return EFI_INVALID_PARAMETER;
	efi_image_record*image=callback_image(domain,args[2]);
	if(!image)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&notifications->lock);
	for(list*l=list_first(notifications->records);l;l=list_next(l)){
		container_val(registration,l,efi_key_notification,node);
		if(!registration->registered||registration->function!=args[2]||!same_pattern(&registration->pattern,&pattern))continue;
		efi_status status=mm_copy_to_user(domain->mm,args[3],&registration->handle,sizeof(registration->handle))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
		mutex_unlock(&notifications->lock);
		efi_image_unref(image);
		return status;
	}
	if(notifications->count>=EFI_KEY_NOTIFICATION_LIMIT){
		mutex_unlock(&notifications->lock);
		efi_image_unref(image);
		return EFI_OUT_OF_RESOURCES;
	}
	efi_key_notification*registration=zalloc(sizeof(*registration));
	if(!registration){
		mutex_unlock(&notifications->lock);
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
	list_obj_add(&notifications->records,&registration->node);
	notifications->count++;
	mutex_unlock(&notifications->lock);
	return EFI_SUCCESS;
fail:
	free(registration);
	mutex_unlock(&notifications->lock);
	efi_image_unref(image);
	return status;
}

efi_status efi_key_notifications_unregister(efi_key_notifications*notifications,uintn_t handle){
	if(!handle)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&notifications->lock);
	efi_status status=EFI_INVALID_PARAMETER;
	for(list*l=list_first(notifications->records);l;l=list_next(l)){
		container_val(registration,l,efi_key_notification,node);
		if(registration->handle!=handle||!registration->registered)continue;
		registration->registered=false;
		efi_notification_call_cancel(notifications->domain,registration->handle);
		efi_image_unref(registration->image);
		registration->image=NULL;
		notifications->count--;
		status=EFI_SUCCESS;
		break;
	}
	mutex_unlock(&notifications->lock);
	return status;
}

efi_status efi_key_notifications_emit(efi_key_notifications*notifications,const efi_key_data*key){
	efi_status result=EFI_SUCCESS;
	mutex_lock_uninterruptible(&notifications->lock);
	for(list*l=list_first(notifications->records);l;l=list_next(l)){
		container_val(registration,l,efi_key_notification,node);
		if(!registration->registered||!matches_key(&registration->pattern,key))continue;
		efi_status status=efi_notification_call_queue(
			notifications->domain,registration->image,0,registration->function,TPL_CALLBACK,
			registration->handle,key,sizeof(*key)
		);
		if(status!=EFI_SUCCESS)result=status;
	}
	mutex_unlock(&notifications->lock);
	return result;
}

void efi_key_notifications_remove_image(efi_key_notifications*notifications,efi_image_record*image){
	mutex_lock_uninterruptible(&notifications->lock);
	for(list*l=list_first(notifications->records);l;l=list_next(l)){
		container_val(registration,l,efi_key_notification,node);
		if(!registration->registered||registration->image!=image)continue;
		registration->registered=false;
		efi_notification_call_cancel(notifications->domain,registration->handle);
		efi_image_unref(registration->image);
		registration->image=NULL;
		notifications->count--;
	}
	mutex_unlock(&notifications->lock);
}

void efi_key_notifications_clear(efi_key_notifications*notifications){
	mutex_lock_uninterruptible(&notifications->lock);
	while(notifications->records){
		container_val(registration,list_first(notifications->records),efi_key_notification,node);
		list_obj_strip(&notifications->records,&registration->node);
		efi_notification_call_cancel(notifications->domain,registration->handle);
		efi_image_unref(registration->image);
		(void)efi_domain_free_owned(notifications->domain,registration->handle,1);
		free(registration);
	}
	notifications->count=0;
	mutex_unlock(&notifications->lock);
}
