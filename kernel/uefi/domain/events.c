/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"domain-private.h"
#include<kernel/time/timer.h>
#include<efi/boot_services.h>

#define EFI_EVENT_UNITS_PER_SECOND UINT64_C(10000000)
#define EFI_EVENT_UNITS_PER_MILLISECOND UINT64_C(10000)

static bool event_now(uint64_t*now){
	timespec value;
	if(!timer_read_timespec(&value)||value.tv_sec<0)return false;
	uint64_t seconds=value.tv_sec;
	if(seconds>UINT64_MAX/EFI_EVENT_UNITS_PER_SECOND)return false;
	uint64_t base=seconds*EFI_EVENT_UNITS_PER_SECOND;
	uint64_t fraction=value.tv_nsec/100;
	if(fraction>UINT64_MAX-base)return false;
	*now=base+fraction;
	return true;
}

static bool live_domain(efi_domain*domain){
	return __atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)==EFI_DOMAIN_LIVE;
}

static efi_domain_event*find_locked(efi_domain*domain,uintn_t handle){
	for(list*l=list_first(domain->events);l;l=list_next(l)){
		container_val(event,l,efi_domain_event,node);
		if(event->handle==handle)return event;
	}
	return NULL;
}

efi_status efi_event_validate(efi_domain*domain,uintn_t handle){
	efi_status status=EFI_INVALID_PARAMETER;
	if(!domain)return status;
	spinlock_lock(&domain->event_lock);
	if(!live_domain(domain))status=EFI_ABORTED;
	else if(find_locked(domain,handle))status=EFI_SUCCESS;
	spinlock_unlock(&domain->event_lock);
	return status;
}

static bool timer_due(efi_domain_event*event,uint64_t now){
	if(!event->timer_active||now<event->deadline)return false;
	event->signaled=true;
	if(!event->period)event->timer_active=false;
	else{
		uint64_t delta=now-event->deadline;
		uint64_t advance=event->period-delta%event->period;
		if(advance>UINT64_MAX-now)event->timer_active=false;
		else event->deadline=now+advance;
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
		if(live_domain(domain)&&backing)efi_domain_free_owned(domain,backing,1);
		free(event);
	}
	wait_queue_wake_all(&domain->event_wait);
}

efi_status efi_event_create(efi_domain*domain,uint32_t type,efi_tpl tpl,uintn_t notify,uintn_t context,uintn_t*handle){
	efi_domain_event*event;
	uintn_t backing=0;
	efi_status status;
	if(!domain||!handle)return EFI_INVALID_PARAMETER;
	switch(type){
		case 0:case EVT_TIMER:break;
		case EVT_NOTIFY_WAIT:case EVT_NOTIFY_SIGNAL:case EVT_TIMER|EVT_NOTIFY_WAIT:case EVT_TIMER|EVT_NOTIFY_SIGNAL:
		case EVT_SIGNAL_EXIT_BOOT_SERVICES:case EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE:
			if(!notify||(tpl!=TPL_CALLBACK&&tpl!=TPL_NOTIFY))return EFI_INVALID_PARAMETER;
			return EFI_UNSUPPORTED;
		default:return EFI_INVALID_PARAMETER;
	}
	/* Notify fields are ignored for event types with no notification. */
	(void)tpl;
	(void)context;
	if(!live_domain(domain))return EFI_ABORTED;
	status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&backing);
	if(status!=EFI_SUCCESS)return status;
	if(!(event=zalloc(sizeof(*event)))){
		efi_domain_free_owned(domain,backing,1);
		return EFI_OUT_OF_RESOURCES;
	}
	event->handle=backing;
	event->backing=backing;
	event->type=type;
	spinlock_lock(&domain->event_lock);
	if(!live_domain(domain)){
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

efi_status efi_event_set_timer(efi_domain*domain,uintn_t handle,efi_timer_delay type,uint64_t trigger){
	efi_domain_event*event;
	uint64_t now,delay;
	if(!domain||(uint32_t)type>timer_relative)return EFI_INVALID_PARAMETER;
	spinlock_lock(&domain->event_lock);
	if(!live_domain(domain)){
		spinlock_unlock(&domain->event_lock);
		return EFI_ABORTED;
	}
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
		spinlock_unlock(&domain->event_lock);
		wait_queue_wake_all(&domain->event_wait);
		return EFI_SUCCESS;
	}
	if(!event_now(&now)){
		spinlock_unlock(&domain->event_lock);
		return EFI_DEVICE_ERROR;
	}
	/* A zero trigger uses the next scheduling tick (the kernel tick is 100 Hz). */
	delay=trigger?:EFI_EVENT_UNITS_PER_SECOND/100;
	if(delay>UINT64_MAX-now){
		spinlock_unlock(&domain->event_lock);
		return EFI_INVALID_PARAMETER;
	}
	event->period=type==timer_periodic?delay:0;
	event->deadline=now+delay;
	event->timer_active=true;
	spinlock_unlock(&domain->event_lock);
	wait_queue_wake_all(&domain->event_wait);
	return EFI_SUCCESS;
}

efi_status efi_event_signal(efi_domain*domain,uintn_t handle){
	efi_domain_event*event;
	if(!domain)return EFI_INVALID_PARAMETER;
	spinlock_lock(&domain->event_lock);
	if(!live_domain(domain)){
		spinlock_unlock(&domain->event_lock);
		return EFI_ABORTED;
	}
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
	uint64_t now=0;
	if(!domain)return EFI_INVALID_PARAMETER;
	spinlock_lock(&domain->event_lock);
	if(!live_domain(domain)){
		spinlock_unlock(&domain->event_lock);
		return EFI_ABORTED;
	}
	event=find_locked(domain,handle);
	if(!event){
		spinlock_unlock(&domain->event_lock);
		return EFI_INVALID_PARAMETER;
	}
	if(event->timer_active&&!event_now(&now)){
		spinlock_unlock(&domain->event_lock);
		return EFI_DEVICE_ERROR;
	}
	timer_due(event,now);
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
	if(!live_domain(domain)){
		spinlock_unlock(&domain->event_lock);
		return EFI_ABORTED;
	}
	event=find_locked(domain,handle);
	if(!event){
		spinlock_unlock(&domain->event_lock);
		return EFI_INVALID_PARAMETER;
	}
	backing=event->backing;
	list_obj_strip(&domain->events,&event->node);
	domain->event_count--;
	spinlock_unlock(&domain->event_lock);
	efi_protocol_remove_event(domain,handle);
	free(event);
	if(backing)efi_domain_free_owned(domain,backing,1);
	wait_queue_wake_all(&domain->event_wait);
	return EFI_SUCCESS;
}

efi_status efi_event_wait(efi_domain*domain,const uintn_t*handles,size_t count,size_t*index){
	if(!domain||!handles||!count||count>EFI_EVENT_LIMIT||!index)return EFI_INVALID_PARAMETER;
	for(;;){
		uint64_t now=0,wait_ms=0;
		bool have_time=event_now(&now);
		spinlock_lock(&domain->event_lock);
		if(!live_domain(domain)){
			spinlock_unlock(&domain->event_lock);
			return EFI_ABORTED;
		}
		for(size_t i=0;i<count;i++){
			efi_domain_event*event=find_locked(domain,handles[i]);
			if(!event){
				*index=i;
				spinlock_unlock(&domain->event_lock);
				return EFI_INVALID_PARAMETER;
			}
			if(event->timer_active&&!have_time){
				spinlock_unlock(&domain->event_lock);
				return EFI_DEVICE_ERROR;
			}
			timer_due(event,now);
			if(event->signaled){
				event->signaled=false;
				*index=i;
				spinlock_unlock(&domain->event_lock);
				return EFI_SUCCESS;
			}
			if(event->timer_active){
				uint64_t remaining=event->deadline>now?event->deadline-now:1;
				uint64_t left=remaining/EFI_EVENT_UNITS_PER_MILLISECOND+(remaining%EFI_EVENT_UNITS_PER_MILLISECOND!=0);
				if(!wait_ms||left<wait_ms)wait_ms=left;
			}
		}
		int r;
		if(wait_ms)r=wait_queue_wait_guarded_timeout(&domain->event_wait,&domain->event_lock,wait_ms);
		else r=wait_queue_wait_guarded(&domain->event_wait,&domain->event_lock);
		spinlock_unlock(&domain->event_lock);
		if(r==EINTR)return EFI_ABORTED;
		if(r&&r!=ETIMEDOUT)return EFI_DEVICE_ERROR;
	}
}
