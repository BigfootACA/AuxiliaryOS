/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"event-private.h"
#include"../execution/image-private.h"

#define EFI_EVENT_UNITS_PER_MILLISECOND UINT64_C(10000)

static uint64_t wait_delay_locked(efi_domain*domain,uint64_t now){
	uint64_t delay=0;
	for(list*l=list_first(domain->events);l;l=list_next(l)){
		container_val(event,l,efi_domain_event,node);
		if(!event->timer_active)continue;
		uint64_t remaining=event->deadline>now?event->deadline-now:1;
		uint64_t ms=remaining/EFI_EVENT_UNITS_PER_MILLISECOND+(remaining%EFI_EVENT_UNITS_PER_MILLISECOND!=0);
		if(!delay||ms<delay)delay=ms;
	}
	return delay;
}

bool efi_event_orphans_locked(efi_domain*domain){
	for(list*l=list_first(domain->events);l;l=list_next(l)){
		container_val(event,l,efi_domain_event,node);
		if(!event->closed&&!event->creator&&event->notify&&event->image_record&&efi_image_notifications_ready(event->image_record))return true;
	}
	return false;
}

efi_status efi_event_dispatch_wait(efi_domain*domain,uintn_t owner){
	for(;;){
		uint64_t now=0;
		bool have_time=efi_event_now(&now);
		spinlock_lock(&domain->event_lock);
		if(!efi_event_live(domain)||domain->dispatcher_stopping){
			spinlock_unlock(&domain->event_lock);
			return EFI_ABORTED;
		}
		if(!efi_event_orphans_locked(domain)){
			spinlock_unlock(&domain->event_lock);
			return EFI_NOT_FOUND;
		}
		if(have_time)efi_event_pump_locked(domain,now);
		if(efi_event_dispatch_ready_locked(domain,owner)){
			spinlock_unlock(&domain->event_lock);
			return EFI_SUCCESS;
		}
		if(domain->callback_owner==owner&&!domain->callback_active)domain->callback_owner=0;
		uint64_t delay=have_time&&!domain->foreground?wait_delay_locked(domain,now):0;
		int r;
		if(delay)r=wait_queue_wait_guarded_timeout(&domain->event_wait,&domain->event_lock,delay);
		else r=wait_queue_wait_guarded(&domain->event_wait,&domain->event_lock);
		spinlock_unlock(&domain->event_lock);
		if(r==EINTR)return EFI_ABORTED;
		if(r&&r!=ETIMEDOUT)return EFI_DEVICE_ERROR;
	}
}

/* EFI_NOT_READY is private here: suspend the service and dispatch guest code. */
efi_status efi_event_wait_continue(
	efi_domain*domain,const uintn_t*handles,size_t count,uintn_t owner,efi_event_wait_cursor*cursor
){
	if(!domain||!handles||!count||count>EFI_EVENT_LIMIT||!cursor)return EFI_INVALID_PARAMETER;
	for(;;){
		uint64_t now=0;
		bool have_time=efi_event_now(&now);
		spinlock_lock(&domain->event_lock);
		if(!efi_event_live(domain)){
			spinlock_unlock(&domain->event_lock);
			return EFI_ABORTED;
		}
		if(have_time)efi_event_pump_locked(domain,now);
		while(cursor->cursor<count){
			size_t i=cursor->cursor;
			efi_domain_event*event=efi_event_find_locked(domain,handles[i]);
			if(!event||(event->type&EVT_NOTIFY_SIGNAL)){
				cursor->index=i;
				spinlock_unlock(&domain->event_lock);
				return EFI_INVALID_PARAMETER;
			}
			efi_event_update_readiness_locked(event);
			if(event->timer_active&&!have_time){
				spinlock_unlock(&domain->event_lock);
				return EFI_DEVICE_ERROR;
			}
			if(event->signaled){
				event->signaled=false;
				cursor->notified=0;
				cursor->index=i;
				spinlock_unlock(&domain->event_lock);
				return EFI_SUCCESS;
			}
			if(cursor->notified){
				if(event->completed==cursor->completed)break;
				cursor->notified=0;
			}else if(!event->signaled&&(event->type&EVT_NOTIFY_WAIT)&&owner){
				efi_event_notify_locked(domain,event);
				cursor->notified=event->handle;
				cursor->completed=event->completed;
				break;
			}
			cursor->cursor++;
		}
		if(efi_event_dispatch_ready_locked(domain,owner)){
			spinlock_unlock(&domain->event_lock);
			return EFI_NOT_READY;
		}
		if(cursor->cursor==count)cursor->cursor=0;
		if(domain->callback_owner==owner&&!domain->callback_active)domain->callback_owner=0;
		uint64_t delay=have_time?wait_delay_locked(domain,now):0;
		int r;
		if(delay)r=wait_queue_wait_guarded_timeout(&domain->event_wait,&domain->event_lock,delay);
		else r=wait_queue_wait_guarded(&domain->event_wait,&domain->event_lock);
		spinlock_unlock(&domain->event_lock);
		if(r==EINTR)return EFI_ABORTED;
		if(r&&r!=ETIMEDOUT)return EFI_DEVICE_ERROR;
	}
}

efi_status efi_event_wait(efi_domain*domain,const uintn_t*handles,size_t count,size_t*index){
	if(!index)return EFI_INVALID_PARAMETER;
	efi_event_wait_cursor cursor={.index=SIZE_MAX};
	efi_status status=efi_event_wait_continue(domain,handles,count,0,&cursor);
	*index=cursor.index;
	return status;
}
