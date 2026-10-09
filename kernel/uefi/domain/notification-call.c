/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"notification-call.h"
#include"event-private.h"
#include"../execution/image-private.h"
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>

static bool function_valid_locked(efi_domain*domain,uintn_t function){
	if(!function||(function&3))return false;
	uintn_t base=mm_pinned_phys(domain->memory);
	if(function<base)return false;
	size_t page=(function-base)/PAGE_SIZE;
	if(page>=domain->pages||domain->records[page].source==EFI_ALLOCATION_FREE||!(domain->records[page].prot&VM_EXEC))return false;
	bool valid=false;
	spinlock_lock(&domain->mm->lock);
	for(list*l=list_first(domain->mm->areas);l;l=list_next(l)){
		container_val(area,l,vm_area,node);
		if(area->start<=function&&function<area->end){
			valid=!!(area->prot&VM_EXEC);
			break;
		}
	}
	spinlock_unlock(&domain->mm->lock);
	return valid;
}

efi_status efi_notification_call_queue(
	efi_domain*domain,efi_image_record*image,uintn_t creator,uintn_t function,efi_tpl tpl,
	uintn_t cookie,const void*payload,size_t length
){
	if(!domain||!image||(length&&!payload)||length>PAGE_SIZE)return EFI_INVALID_PARAMETER;
	if(image->domain!=domain)return EFI_ACCESS_DENIED;
	if(tpl!=TPL_APPLICATION&&tpl!=TPL_CALLBACK)return EFI_INVALID_PARAMETER;
	if(!efi_event_live(domain))return EFI_ABORTED;
	uintn_t backing=0;
	efi_status status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ,&backing);
	if(status!=EFI_SUCCESS)return status;
	efi_domain_event*event=zalloc(sizeof(*event));
	if(!event){
		(void)efi_domain_free_owned(domain,backing,1);
		return EFI_OUT_OF_RESOURCES;
	}
	if(length)memcpy((void*)mm_phys_to_virt(backing),payload,length);
	event->handle=event->backing=backing;
	event->refs=1;
	event->type=EVT_NOTIFY_SIGNAL;
	event->tpl=tpl;
	event->notify=function;
	event->creator=creator;
	event->abi=EFI_NOTIFICATION_SINGLE_ARGUMENT;
	event->argument=length?backing:0;
	event->argument_size=length;
	event->cancellation_cookie=cookie;
	event->one_shot=true;
	/* Unload and callback dispatch both acquire domain_lock before event_lock. */
	mutex_lock_uninterruptible(&domain->lock);
	if(!efi_event_live(domain))status=EFI_ABORTED;
	else if(!image->registered||!efi_image_notifications_ready(image))status=EFI_ACCESS_DENIED;
	else if(!function_valid_locked(domain,function))status=EFI_INVALID_PARAMETER;
	else{
		spinlock_lock(&domain->event_lock);
		if(domain->event_count>=EFI_EVENT_LIMIT)status=EFI_OUT_OF_RESOURCES;
		else{
			event->image_record=efi_image_ref(image);
			event->image=image->metadata;
			list_obj_add(&domain->events,&event->node);
			domain->event_count++;
			efi_event_signal_locked(domain,event);
		}
		spinlock_unlock(&domain->event_lock);
	}
	mutex_unlock(&domain->lock);
	if(status!=EFI_SUCCESS)efi_event_release(domain,event);
	else wait_queue_wake_all(&domain->event_wait);
	return status;
}

void efi_notification_call_cancel(efi_domain*domain,uintn_t cookie){
	if(!domain)return;
	list*detached=NULL;
	spinlock_lock(&domain->event_lock);
	list*next;
	for(list*l=list_first(domain->events);l;l=next){
		next=list_next(l);
		container_val(event,l,efi_domain_event,node);
		if(!event->one_shot||event->cancellation_cookie!=cookie)continue;
		list_obj_strip(&domain->events,&event->node);
		if(event->queued)list_obj_strip(&domain->event_notifications,&event->notify_node);
		event->queued=false;
		event->closed=true;
		domain->event_count--;
		list_obj_add(&detached,&event->node);
	}
	spinlock_unlock(&domain->event_lock);
	while(detached){
		container_val(event,list_first(detached),efi_domain_event,node);
		list_obj_strip(&detached,&event->node);
		efi_protocol_remove_event(domain,event->handle);
		efi_event_release(domain,event);
	}
	wait_queue_wake_all(&domain->event_wait);
}
