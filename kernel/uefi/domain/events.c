/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"domain-private.h"
#include<kernel/time/timer.h>
#include<efi/boot_services.h>

#define EFI_EVENT_LIMIT 128U

static efi_domain_event*find_locked(efi_domain*domain,uintn_t handle){
	for(list*l=list_first(domain->events);l;l=list_next(l)){
		container_val(event,l,efi_domain_event,node);
		if(event->handle==handle)return event;
	}
	return NULL;
}

static bool timer_due(efi_domain_event*event,uint64_t now){
	if(!event->timer_active||now<event->deadline)return false;
	event->signaled=true;
	if(!event->period)event->timer_active=false;
	else{
		do{
			if(UINT64_MAX-event->deadline<event->period){
				event->deadline=UINT64_MAX;
				break;
			}
			event->deadline+=event->period;
		}while(event->deadline<=now);
	}
	return true;
}

void efi_events_clear(efi_domain*domain){
	for(;;){
		efi_domain_event*event;
		uintn_t backing;
		spinlock_lock(&domain->event_lock);
		if(!domain->events){
			domain->event_count=0;
			spinlock_unlock(&domain->event_lock);
			break;
		}
		container_val(found,list_first(domain->events),efi_domain_event,node);
		event=found;
		backing=event->backing;
		list_obj_strip(&domain->events,&event->node);
		domain->event_count--;
		spinlock_unlock(&domain->event_lock);
		if(domain->state==EFI_DOMAIN_LIVE&&backing)efi_domain_free_owned(domain,backing,1);
		free(event);
	}
	wait_queue_wake_all(&domain->event_wait);
}

efi_status efi_event_create(
	efi_domain*domain,uint32_t type,efi_tpl tpl,uintn_t notify,uintn_t context,uintn_t*handle
){
	efi_domain_event*event;
	uintn_t backing=0;
	if(!domain||!handle||tpl>TPL_HIGH_LEVEL)return EFI_INVALID_PARAMETER;
	if(notify)return EFI_UNSUPPORTED;
	if(!(type&(EVT_TIMER|EVT_NOTIFY_WAIT|EVT_NOTIFY_SIGNAL|EVT_RUNTIME)))return EFI_INVALID_PARAMETER;
	if(type&~(EVT_TIMER|EVT_NOTIFY_WAIT|EVT_NOTIFY_SIGNAL|EVT_RUNTIME))return EFI_INVALID_PARAMETER;
	if(efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&backing)!=EFI_SUCCESS)return EFI_OUT_OF_RESOURCES;
	if(!(event=zalloc(sizeof(*event)))){
		efi_domain_free_owned(domain,backing,1);
		return EFI_OUT_OF_RESOURCES;
	}
	event->handle=backing;
	event->backing=backing;
	event->type=type;
	event->tpl=tpl;
	event->notify=notify;
	event->context=context;
	spinlock_lock(&domain->event_lock);
	if(domain->state!=EFI_DOMAIN_LIVE){
		spinlock_unlock(&domain->event_lock);
		free(event);
		efi_domain_free_owned(domain,backing,1);
		return EFI_ABORTED;
	}
	if(domain->event_count>=EFI_EVENT_LIMIT){
		spinlock_unlock(&domain->event_lock);
		free(event);
		efi_domain_free_owned(domain,backing,1);
		return EFI_OUT_OF_RESOURCES;
	}
	list_obj_add(&domain->events,&event->node);
	domain->event_count++;
	*handle=event->handle;
	spinlock_unlock(&domain->event_lock);
	return EFI_SUCCESS;
}

efi_status efi_event_set_timer(efi_domain*domain,uintn_t handle,uint32_t type,uint64_t trigger){
	efi_domain_event*event;
	uint64_t now,delay;
	if(!domain||type>timer_relative)return EFI_INVALID_PARAMETER;
	spinlock_lock(&domain->event_lock);
	event=find_locked(domain,handle);
	if(!event){
		spinlock_unlock(&domain->event_lock);
		return EFI_INVALID_PARAMETER;
	}
	if(!(event->type&EVT_TIMER)){
		spinlock_unlock(&domain->event_lock);
		return EFI_INVALID_PARAMETER;
	}
	if(type==timer_cancel){
		event->timer_active=false;
		event->period=0;
		event->signaled=false;
		spinlock_unlock(&domain->event_lock);
		return EFI_SUCCESS;
	}
	if(type==timer_periodic&&trigger==0){
		spinlock_unlock(&domain->event_lock);
		return EFI_INVALID_PARAMETER;
	}
	delay=trigger>UINT64_MAX-9999?UINT64_MAX/10000:(trigger+9999)/10000;
	if(!delay)delay=1;
	now=timer_read_milliseconds();
	event->period=type==timer_periodic?delay:0;
	event->deadline=delay>UINT64_MAX-now?UINT64_MAX:now+delay;
	event->timer_active=true;
	event->signaled=false;
	spinlock_unlock(&domain->event_lock);
	wait_queue_wake_all(&domain->event_wait);
	return EFI_SUCCESS;
}

efi_status efi_event_signal(efi_domain*domain,uintn_t handle){
	efi_domain_event*event;
	if(!domain)return EFI_INVALID_PARAMETER;
	spinlock_lock(&domain->event_lock);
	event=find_locked(domain,handle);
	if(!event){
		spinlock_unlock(&domain->event_lock);
		return EFI_INVALID_PARAMETER;
	}
	event->signaled=true;
	spinlock_unlock(&domain->event_lock);
	wait_queue_wake_all(&domain->event_wait);
	return EFI_SUCCESS;
}

efi_status efi_event_check(efi_domain*domain,uintn_t handle){
	efi_domain_event*event;
	if(!domain)return EFI_INVALID_PARAMETER;
	spinlock_lock(&domain->event_lock);
	event=find_locked(domain,handle);
	if(!event){
		spinlock_unlock(&domain->event_lock);
		return EFI_INVALID_PARAMETER;
	}
	timer_due(event,timer_read_milliseconds());
	if(!event->signaled){
		spinlock_unlock(&domain->event_lock);
		return EFI_NOT_READY;
	}
	event->signaled=false;
	spinlock_unlock(&domain->event_lock);
	return EFI_SUCCESS;
}

efi_status efi_event_close(efi_domain*domain,uintn_t handle){
	efi_domain_event*event;
	uintn_t backing;
	if(!domain)return EFI_INVALID_PARAMETER;
	spinlock_lock(&domain->event_lock);
	event=find_locked(domain,handle);
	if(!event){
		spinlock_unlock(&domain->event_lock);
		return EFI_INVALID_PARAMETER;
	}
	backing=event->backing;
	list_obj_strip(&domain->events,&event->node);
	domain->event_count--;
	spinlock_unlock(&domain->event_lock);
	free(event);
	if(backing)efi_domain_free_owned(domain,backing,1);
	wait_queue_wake_all(&domain->event_wait);
	return EFI_SUCCESS;
}

efi_status efi_event_wait(
	efi_domain*domain,const uintn_t*handles,size_t count,size_t*index
){
	if(!domain||!handles||!count||count>EFI_EVENT_LIMIT||!index)return EFI_INVALID_PARAMETER;
	for(;;){
		uint64_t now=timer_read_milliseconds(),wait_ms=0;
		spinlock_lock(&domain->event_lock);
		if(domain->state!=EFI_DOMAIN_LIVE){
			spinlock_unlock(&domain->event_lock);
			return EFI_ABORTED;
		}
		for(size_t i=0;i<count;i++){
			efi_domain_event*event=find_locked(domain,handles[i]);
			if(!event){
				spinlock_unlock(&domain->event_lock);
				return EFI_INVALID_PARAMETER;
			}
			timer_due(event,now);
			if(event->signaled){
				event->signaled=false;
				*index=i;
				spinlock_unlock(&domain->event_lock);
				return EFI_SUCCESS;
			}
			if(event->timer_active){
				uint64_t left=event->deadline>now?event->deadline-now:1;
				if(!wait_ms||left<wait_ms)wait_ms=left;
			}
		}
		int r=wait_ms?
			wait_queue_wait_guarded_timeout(&domain->event_wait,&domain->event_lock,wait_ms):
			wait_queue_wait_guarded(&domain->event_wait,&domain->event_lock);
		if(r==EINTR){
			spinlock_unlock(&domain->event_lock);
			return EFI_ABORTED;
		}
		spinlock_unlock(&domain->event_lock);
	}
}
