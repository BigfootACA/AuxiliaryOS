/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"event-private.h"
#include"../execution/image-private.h"
#include<kernel/time/timer.h>
#include<efi/boot_services.h>

#define EFI_EVENT_UNITS_PER_SECOND UINT64_C(10000000)
bool efi_event_now(uint64_t*now){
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

bool efi_event_live(efi_domain*domain){
	return __atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)==EFI_DOMAIN_LIVE;
}

void efi_event_update_readiness_locked(efi_domain_event*event){
	if(event->readiness&&!event->closed){
		bool ready=event->readiness(event->readiness_context);
		if(ready&&!event->signaled)event->signaled=true;
		else if(!ready&&event->signaled&&!event->timer_active)event->signaled=false;
	}
}

efi_status efi_event_set_readiness(efi_domain*domain,uintn_t handle,efi_event_readiness readiness,void*context){
	if(!domain)return EFI_INVALID_PARAMETER;
	spinlock_lock(&domain->event_lock);
	efi_domain_event*event=efi_event_find_locked(domain,handle);
	efi_status status=EFI_SUCCESS;
	if(!event||event->closed||event->type)status=EFI_INVALID_PARAMETER;
	else if(readiness&&!efi_event_live(domain))status=EFI_ABORTED;
	else{
		event->readiness=readiness;
		event->readiness_context=context;
		efi_event_update_readiness_locked(event);
	}
	spinlock_unlock(&domain->event_lock);
	if(status==EFI_SUCCESS)wait_queue_wake_all(&domain->event_wait);
	return status;
}

efi_domain_event*efi_event_find_locked(efi_domain*domain,uintn_t handle){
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
	if(!efi_event_live(domain))status=EFI_ABORTED;
	else{
		efi_domain_event*event=efi_event_find_locked(domain,handle);
		if(event&&!event->persistent_call)status=EFI_SUCCESS;
	}
	spinlock_unlock(&domain->event_lock);
	return status;
}

efi_status efi_event_pin(efi_domain*domain,uintn_t handle,efi_domain_event**output){
	if(!domain||!output)return EFI_INVALID_PARAMETER;
	efi_status status=EFI_INVALID_PARAMETER;
	spinlock_lock(&domain->event_lock);
	efi_domain_event*event=efi_event_find_locked(domain,handle);
	if(!efi_event_live(domain))status=EFI_ABORTED;
	else if(event&&!event->closed){
		if(event->refs==UINT_MAX)status=EFI_OUT_OF_RESOURCES;
		else{
			event->refs++;
			*output=event;
			status=EFI_SUCCESS;
		}
	}
	spinlock_unlock(&domain->event_lock);
	return status;
}

efi_status efi_event_signal_pin(efi_domain*domain,efi_domain_event*event){
	if(!domain||!event)return EFI_INVALID_PARAMETER;
	efi_status status=EFI_SUCCESS;
	spinlock_lock(&domain->event_lock);
	if(!efi_event_live(domain))status=EFI_ABORTED;
	else if(event->closed)status=EFI_INVALID_PARAMETER;
	else efi_event_signal_locked(domain,event);
	spinlock_unlock(&domain->event_lock);
	if(status==EFI_SUCCESS)wait_queue_wake_all(&domain->event_wait);
	return status;
}

bool efi_event_timer_due_locked(efi_domain*domain,efi_domain_event*event,uint64_t now){
	if(!event->timer_active||now<event->deadline)return false;
	efi_event_signal_locked(domain,event);
	if(!event->period)event->timer_active=false;
	else{
		uint64_t delta=now-event->deadline;
		uint64_t advance=event->period-delta%event->period;
		if(advance>UINT64_MAX-now)event->timer_active=false;
		else event->deadline=now+advance;
	}
	return true;
}

void efi_event_release(efi_domain*domain,efi_domain_event*event){
	spinlock_lock(&domain->event_lock);
	bool last=!--event->refs;
	spinlock_unlock(&domain->event_lock);
	if(!last)return;
	if(event->call.ops){
		if(!event->call_completed)event->call.ops->complete(domain,event->call.data,EFI_ABORTED);
		event->call.ops->release(domain,event->call.data);
	}
	if(efi_event_live(domain)&&event->backing)efi_domain_free_owned(domain,event->backing,1);
	efi_image_unref(event->image_record);
	free(event);
}

void efi_events_clear(efi_domain*domain){
	for(;;){
		efi_domain_event*event;
		spinlock_lock(&domain->event_lock);
		if(!domain->events){
			domain->event_count=0;
			spinlock_unlock(&domain->event_lock);
			break;
		}
		container_val(found,list_first(domain->events),efi_domain_event,node);
		event=found;
		list_obj_strip(&domain->events,&event->node);
		event->closed=true;
		if(event->queued)list_obj_strip(&domain->event_notifications,&event->notify_node);
		event->queued=false;
		domain->event_count--;
		spinlock_unlock(&domain->event_lock);
		efi_event_release(domain,event);
	}
	wait_queue_wake_all(&domain->event_wait);
}

efi_status efi_event_create_ex(
	efi_domain*domain,uint32_t type,efi_tpl tpl,uintn_t notify,uintn_t context,const efi_guid*group,uintn_t*handle
){
	efi_domain_event*event;
	uintn_t backing=0;
	efi_status status;
	if(!domain||!handle)return EFI_INVALID_PARAMETER;
	switch(type){
		case 0:case EVT_TIMER:break;
		case EVT_NOTIFY_WAIT:case EVT_NOTIFY_SIGNAL:case EVT_TIMER|EVT_NOTIFY_WAIT:case EVT_TIMER|EVT_NOTIFY_SIGNAL:
		case EVT_SIGNAL_EXIT_BOOT_SERVICES:case EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE:
			if(!notify||(tpl!=TPL_CALLBACK&&tpl!=TPL_NOTIFY))return EFI_INVALID_PARAMETER;
			break;
		default:return EFI_INVALID_PARAMETER;
	}
	if(group&&(type==EVT_SIGNAL_EXIT_BOOT_SERVICES||type==EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE))return EFI_INVALID_PARAMETER;
	if(group&&!memcmp(group,&gEfiEventExitBootServicesGuid,sizeof(*group)))type=EVT_SIGNAL_EXIT_BOOT_SERVICES;
	if(group&&!memcmp(group,&gEfiEventVirtualAddressChangeGuid,sizeof(*group)))type=EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE;
	if((type&(EVT_NOTIFY_WAIT|EVT_NOTIFY_SIGNAL))&&(!notify||(tpl!=TPL_CALLBACK&&tpl!=TPL_NOTIFY)))return EFI_INVALID_PARAMETER;
	if(!group&&type==EVT_SIGNAL_EXIT_BOOT_SERVICES)group=&gEfiEventExitBootServicesGuid;
	if(!group&&type==EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE)group=&gEfiEventVirtualAddressChangeGuid;
	if(!efi_event_live(domain))return EFI_ABORTED;
	efi_memory_type memory_type=(type&EVT_RUNTIME)?efi_rs_data:efi_bs_data;
	status=efi_domain_allocate_owned(domain,memory_type,1,VM_READ|VM_WRITE,&backing);
	if(status!=EFI_SUCCESS)return status;
	if(!(event=zalloc(sizeof(*event)))){
		efi_domain_free_owned(domain,backing,1);
		return EFI_OUT_OF_RESOURCES;
	}
	event->handle=backing;
	event->backing=backing;
	event->type=type;
	event->refs=1;
	if(type&(EVT_NOTIFY_WAIT|EVT_NOTIFY_SIGNAL)){
		event->tpl=tpl;
		event->notify=notify;
		event->context=context;
	}
	if(group)event->group=*group,event->grouped=true;
	spinlock_lock(&domain->event_lock);
	if(!efi_event_live(domain)){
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
	if(group&&!memcmp(group,&gEfiEventMemoryMapChangeGuid,sizeof(*group))){
		bool existing=false;
		for(list*l=list_first(domain->events);l;l=list_next(l)){
			container_val(member,l,efi_domain_event,node);
			if(member->grouped&&!memcmp(&member->group,group,sizeof(*group)))existing=true;
		}
		if(!existing)domain->event_memory_generation=mm_inventory_version();
	}
	list_obj_add(&domain->events,&event->node);
	domain->event_count++;
	*handle=event->handle;
	spinlock_unlock(&domain->event_lock);
	return EFI_SUCCESS;
}

efi_status efi_event_create(efi_domain*domain,uint32_t type,efi_tpl tpl,uintn_t notify,uintn_t context,uintn_t*handle){
	return efi_event_create_ex(domain,type,tpl,notify,context,NULL,handle);
}

efi_status efi_event_set_timer(efi_domain*domain,uintn_t handle,efi_timer_delay type,uint64_t trigger){
	efi_domain_event*event;
	uint64_t now,delay;
	if(!domain||(uint32_t)type>timer_relative)return EFI_INVALID_PARAMETER;
	spinlock_lock(&domain->event_lock);
	if(!efi_event_live(domain)){
		spinlock_unlock(&domain->event_lock);
		return EFI_ABORTED;
	}
	event=efi_event_find_locked(domain,handle);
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
	if(!efi_event_now(&now)){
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
	if(!efi_event_live(domain)){
		spinlock_unlock(&domain->event_lock);
		return EFI_ABORTED;
	}
	event=efi_event_find_locked(domain,handle);
	if(!event||event->persistent_call){
		spinlock_unlock(&domain->event_lock);
		return EFI_INVALID_PARAMETER;
	}
	efi_event_signal_locked(domain,event);
	spinlock_unlock(&domain->event_lock);
	wait_queue_wake_all(&domain->event_wait);
	return EFI_SUCCESS;
}

efi_status efi_event_check(efi_domain*domain,uintn_t handle){
	return efi_event_check_call(domain,handle,0,NULL);
}

efi_status efi_event_close(efi_domain*domain,uintn_t handle){
	efi_domain_event*event;
	if(!domain)return EFI_INVALID_PARAMETER;
	spinlock_lock(&domain->event_lock);
	if(!efi_event_live(domain)){
		spinlock_unlock(&domain->event_lock);
		return EFI_ABORTED;
	}
	event=efi_event_find_locked(domain,handle);
	if(!event||event->persistent_call){
		spinlock_unlock(&domain->event_lock);
		return EFI_INVALID_PARAMETER;
	}
	list_obj_strip(&domain->events,&event->node);
	if(event->queued)list_obj_strip(&domain->event_notifications,&event->notify_node);
	event->queued=false;
	event->closed=true;
	domain->event_count--;
	spinlock_unlock(&domain->event_lock);
	efi_protocol_remove_event(domain,handle);
	efi_event_release(domain,event);
	wait_queue_wake_all(&domain->event_wait);
	return EFI_SUCCESS;
}
