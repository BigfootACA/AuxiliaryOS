/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"notification-call.h"
#include"event-private.h"
#include"memory-arena.h"
#include"../execution/image-private.h"
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>

static bool function_valid_locked(efi_domain*domain,uintn_t function){
	if(!function||(function&3))return false;
	efi_arena_view view;
	if(!efi_arena_find_locked(domain,function,&view))return false;
	size_t page=(function-mm_pinned_phys(view.memory))/PAGE_SIZE;
	efi_page_record*record=efi_arena_record(&view,page);
	if(record->source==EFI_ALLOCATION_FREE||!(record->prot&VM_EXEC))return false;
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

static efi_status queue_call(
	efi_domain*domain,efi_image_record*image,uintn_t creator,uintn_t function,efi_tpl tpl,
	uintn_t cookie,const void*payload,size_t length,const efi_notification_call*call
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
	if(call){
		event->abi=EFI_NOTIFICATION_SCALAR_ARGUMENTS;
		event->call=*call;
		memzero(event->call.arguments,sizeof(event->call.arguments));
		memcpy(event->call.arguments,call->arguments,call->count*sizeof(call->arguments[0]));
	}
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
	if(status!=EFI_SUCCESS){
		event->call.ops=NULL;
		efi_event_release(domain,event);
	}
	else wait_queue_wake_all(&domain->event_wait);
	return status;
}

efi_status efi_notification_call_queue(
	efi_domain*domain,efi_image_record*image,uintn_t creator,uintn_t function,efi_tpl tpl,
	uintn_t cookie,const void*payload,size_t length
){
	return queue_call(domain,image,creator,function,tpl,cookie,payload,length,NULL);
}

efi_status efi_notification_call_queue_scalars(
	efi_domain*domain,efi_image_record*image,uintn_t creator,uintn_t function,efi_tpl tpl,
	uintn_t cookie,const efi_notification_call*call
){
	if(!call||call->count>EFI_NOTIFICATION_ARGUMENT_MAX||!call->ops||!call->ops->complete||!call->ops->release)return EFI_INVALID_PARAMETER;
	return queue_call(domain,image,creator,function,tpl,cookie,NULL,0,call);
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
