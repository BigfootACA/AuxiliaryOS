/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"event-private.h"
#include"../execution/image-private.h"

void efi_event_notify_locked(efi_domain*domain,efi_domain_event*event){
	if(event->closed||!event->notify||event->queued)return;
	list_obj_add(&domain->event_notifications,&event->notify_node);
	event->queued=true;
}

static void signal_one_locked(efi_domain*domain,efi_domain_event*event){
	if(event->signaled)return;
	event->signaled=true;
	if(event->type&EVT_NOTIFY_SIGNAL)efi_event_notify_locked(domain,event);
}

void efi_event_signal_locked(efi_domain*domain,efi_domain_event*event){
	if(!event->grouped){
		signal_one_locked(domain,event);
		return;
	}
	/* Set every member's state before any notification can be dispatched. */
	for(list*l=list_first(domain->events);l;l=list_next(l)){
		container_val(member,l,efi_domain_event,node);
		if(member->grouped&&!memcmp(&member->group,&event->group,sizeof(event->group)))signal_one_locked(domain,member);
	}
}

void efi_events_signal_group(efi_domain*domain,const efi_guid*group){
	spinlock_lock(&domain->event_lock);
	if(efi_event_live(domain)){
		if(!memcmp(group,&gEfiEventReadyToBootGuid,sizeof(*group)))
			__atomic_store_n(&domain->ready_to_boot,true,__ATOMIC_RELEASE);
		for(list*l=list_first(domain->events);l;l=list_next(l)){
			container_val(event,l,efi_domain_event,node);
			if(event->grouped&&!memcmp(&event->group,group,sizeof(*group)))signal_one_locked(domain,event);
		}
	}
	spinlock_unlock(&domain->event_lock);
	wait_queue_wake_all(&domain->event_wait);
}

void efi_event_pump_locked(efi_domain*domain,uint64_t now){
	uint64_t version;
	bool changed=mm_inventory_read_begin(&version)&&mm_inventory_snapshot_valid(version)&&version!=domain->event_memory_generation;
	if(changed)domain->event_memory_generation=version;
	for(list*l=list_first(domain->events);l;l=list_next(l)){
		container_val(event,l,efi_domain_event,node);
		if(changed&&event->grouped&&!memcmp(&event->group,&gEfiEventMemoryMapChangeGuid,sizeof(event->group)))
			signal_one_locked(domain,event);
		efi_event_timer_due_locked(domain,event,now);
	}
}

static efi_tpl threshold_locked(efi_domain*domain){
	efi_tpl threshold=TPL_APPLICATION;
	for(efi_tpl tpl=TPL_HIGH_LEVEL;tpl>TPL_APPLICATION;tpl--)if(domain->tpl_count[tpl]){
		threshold=tpl;
		break;
	}
	return threshold;
}

static efi_domain_event*next_locked(efi_domain*domain,uintn_t owner,bool irq_enabled){
	efi_domain_event*best=NULL;
	if(domain->boot_exit_owner&&owner!=domain->boot_exit_owner&&
		!(domain->callback_active&&domain->callback_owner==owner))return NULL;
	if(owner==domain->dispatcher_actor&&domain->foreground&&(!domain->callback_active||domain->callback_owner!=owner))return NULL;
	if(owner!=domain->dispatcher_actor&&domain->callback_owner==domain->dispatcher_actor&&!domain->callback_active)domain->callback_owner=0;
	if(!owner||(domain->callback_owner&&domain->callback_owner!=owner))return NULL;
	efi_tpl threshold=threshold_locked(domain);
	bool before_exit_pending=false;
	for(list*l=list_first(domain->events);l;l=list_next(l)){
		container_val(event,l,efi_domain_event,node);
		if(event->grouped&&!memcmp(&event->group,&gEfiEventBeforeExitBootServicesGuid,sizeof(event->group))&&
			(event->queued||event->running)){
			before_exit_pending=true;
			break;
		}
	}
	for(list*l=list_first(domain->event_notifications);l;l=list_next(l)){
		container_val(event,l,efi_domain_event,notify_node);
		if(event->closed||event->running)continue;
		if(!irq_enabled&&(event->call.flags&EFI_NOTIFICATION_INTERRUPT))continue;
		bool application=event->one_shot&&event->abi!=EFI_NOTIFICATION_EVENT_CONTEXT&&event->tpl==TPL_APPLICATION;
		bool before_exit=event->grouped&&
			!memcmp(&event->group,&gEfiEventBeforeExitBootServicesGuid,sizeof(event->group));
		bool exiting=owner==domain->boot_exit_owner&&event->grouped&&
			(before_exit||!memcmp(&event->group,&gEfiEventExitBootServicesGuid,sizeof(event->group)));
		if(owner==domain->boot_exit_owner&&!before_exit&&event->grouped&&
			!memcmp(&event->group,&gEfiEventExitBootServicesGuid,sizeof(event->group))&&before_exit_pending)continue;
		/* Exit ownership bypasses another frozen thread's TPL only between
		 * callbacks. A running notification still obeys normal nesting order. */
		if((!exiting||domain->callback_active)&&event->tpl<=threshold&&!(application&&threshold==TPL_APPLICATION&&!domain->callback_active))continue;
		if(owner==domain->dispatcher_actor&&(!event->image_record||event->creator))continue;
		if(event->image_record&&!efi_image_notifications_ready(event->image_record))continue;
		if(event->creator&&event->creator!=owner&&!exiting)continue;
		if(!best||event->tpl>best->tpl)best=event;
	}
	return best;
}

bool efi_event_dispatch_ready_enabled_locked(efi_domain*domain,uintn_t owner,bool irq_enabled){
	if(!next_locked(domain,owner,irq_enabled))return false;
	domain->callback_owner=owner;
	return true;
}

bool efi_event_dispatch_ready_locked(efi_domain*domain,uintn_t owner){
	return efi_event_dispatch_ready_enabled_locked(domain,owner,true);
}

bool efi_event_take_enabled(efi_domain*domain,uintn_t owner,efi_event_notification*notification,bool irq_enabled){
	uint64_t now;
	if(!domain||!notification)return false;
	/* Serialize image pin acquisition against Start/Unload transitions. */
	mutex_lock_uninterruptible(&domain->lock);
	spinlock_lock(&domain->event_lock);
	if(!efi_event_live(domain)){
		spinlock_unlock(&domain->event_lock);
		mutex_unlock(&domain->lock);
		return false;
	}
	if(efi_event_now(&now))efi_event_pump_locked(domain,now);
	efi_domain_event*event=next_locked(domain,owner,irq_enabled);
	if(!event){
		spinlock_unlock(&domain->event_lock);
		mutex_unlock(&domain->lock);
		return false;
	}
	if(event->image_record&&!efi_image_callback_pin_locked(event->image_record)){
		spinlock_unlock(&domain->event_lock);
		mutex_unlock(&domain->lock);
		return false;
	}
	list_obj_strip(&domain->event_notifications,&event->notify_node);
	event->queued=false;
	event->running=true;
	if(event->persistent_call)event->call_completed=false;
	event->refs++;
	if(event->type&EVT_NOTIFY_SIGNAL)event->signaled=false;
	domain->callback_active++;
	domain->callback_owner=owner;
	*notification=(efi_event_notification){
		.event=event,
		.handle=event->handle,
		.function=event->notify,
		.context=event->context,
		.abi=event->abi,
		.argument=event->argument,
		.argument_size=event->argument_size,
		.tpl=event->tpl,
		.image=event->image,
		.image_record=event->image_record,
	};
	notification->argument_count=event->call.count;
	memcpy(notification->arguments,event->call.arguments,sizeof(notification->arguments));
	spinlock_unlock(&domain->event_lock);
	mutex_unlock(&domain->lock);
	wait_queue_wake_all(&domain->event_wait);
	return true;
}

bool efi_event_take(efi_domain*domain,uintn_t owner,efi_event_notification*notification){
	return efi_event_take_enabled(domain,owner,notification,true);
}

void efi_event_complete_status(efi_domain*domain,efi_domain_event*event,efi_status status){
	if(!domain||!event)return;
	spinlock_lock(&domain->event_lock);
	efi_image_record*record=event->image_record;
	if(event->closed)status=EFI_ABORTED;
	bool completion=event->call.ops&&!event->call_completed;
	event->call_completed=true;
	spinlock_unlock(&domain->event_lock);
	if(completion)event->call.ops->complete(domain,event->call.data,status);
	spinlock_lock(&domain->event_lock);
	bool removed=event->one_shot&&!event->closed;
	if(removed){
		list_obj_strip(&domain->events,&event->node);
		if(event->queued)list_obj_strip(&domain->event_notifications,&event->notify_node);
		event->queued=false;
		event->closed=true;
		domain->event_count--;
	}
	event->running=false;
	event->completed++;
	domain->callback_active--;
	spinlock_unlock(&domain->event_lock);
	efi_image_call_put(record);
	if(removed){
		efi_protocol_remove_event(domain,event->handle);
		efi_event_release(domain,event);
	}
	efi_event_release(domain,event);
	wait_queue_wake_all(&domain->event_wait);
}

void efi_event_complete(efi_domain*domain,efi_domain_event*event){
	efi_event_complete_status(domain,event,EFI_ABORTED);
}

void efi_event_dispatch_idle(efi_domain*domain,uintn_t owner){
	bool released=false;
	spinlock_lock(&domain->event_lock);
	if(domain->callback_owner==owner&&!domain->callback_active){
		domain->callback_owner=0;
		released=true;
	}
	spinlock_unlock(&domain->event_lock);
	if(released)wait_queue_wake_all(&domain->event_wait);
}

void efi_event_tpl_change(efi_domain*domain,efi_tpl old,efi_tpl next){
	spinlock_lock(&domain->event_lock);
	if(old>=TPL_APPLICATION&&old<=TPL_HIGH_LEVEL&&domain->tpl_count[old])domain->tpl_count[old]--;
	if(next>=TPL_APPLICATION&&next<=TPL_HIGH_LEVEL)domain->tpl_count[next]++;
	spinlock_unlock(&domain->event_lock);
	wait_queue_wake_all(&domain->event_wait);
}

static efi_status check_locked(efi_domain*domain,uintn_t handle,bool notify){
	efi_domain_event*event=efi_event_find_locked(domain,handle);
	if(!event||(event->type&EVT_NOTIFY_SIGNAL))return EFI_INVALID_PARAMETER;
	efi_event_update_readiness_locked(event);
	uint64_t now;
	if(event->timer_active){
		if(!efi_event_now(&now))return EFI_DEVICE_ERROR;
		efi_event_timer_due_locked(domain,event,now);
	}
	if(event->signaled){
		event->signaled=false;
		return EFI_SUCCESS;
	}
	if(notify&&(event->type&EVT_NOTIFY_WAIT))efi_event_notify_locked(domain,event);
	return EFI_NOT_READY;
}

efi_status efi_event_check_call(efi_domain*domain,uintn_t handle,uintn_t owner,efi_event_wait_cursor*cursor){
	if(!domain)return EFI_INVALID_PARAMETER;
	spinlock_lock(&domain->event_lock);
	efi_status status=EFI_ABORTED;
	if(efi_event_live(domain))status=check_locked(domain,handle,true);
	if(status==EFI_NOT_READY&&cursor&&owner){
		efi_domain_event*event=efi_event_find_locked(domain,handle);
		if(
			event&&event->queued&&(!event->creator||event->creator==owner)&&event->tpl>threshold_locked(domain)&&
			efi_event_dispatch_ready_locked(domain,owner)
		){
			cursor->notified=handle;
			cursor->completed=event->completed;
		}
	}
	spinlock_unlock(&domain->event_lock);
	return status;
}

bool efi_event_check_pending(efi_domain*domain,efi_event_wait_cursor*cursor){
	spinlock_lock(&domain->event_lock);
	efi_domain_event*event=efi_event_find_locked(domain,cursor->notified);
	bool pending=event&&!event->signaled&&event->completed==cursor->completed&&efi_event_live(domain);
	spinlock_unlock(&domain->event_lock);
	return pending;
}

void efi_event_creator(efi_domain*domain,uintn_t handle,uintn_t owner){
	spinlock_lock(&domain->event_lock);
	efi_domain_event*event=efi_event_find_locked(domain,handle);
	if(event)event->creator=owner;
	spinlock_unlock(&domain->event_lock);
}

void efi_event_image(efi_domain*domain,uintn_t handle,efi_image_record*image){
	efi_image_record*old=NULL;
	efi_image_ref(image);
	spinlock_lock(&domain->event_lock);
	efi_domain_event*event=efi_event_find_locked(domain,handle);
	if(event&&!event->running){
		old=event->image_record;
		event->image_record=image;
		event->image=image?image->metadata:0;
	}else old=image;
	spinlock_unlock(&domain->event_lock);
	efi_image_unref(old);
}

void efi_events_reassign_owner(efi_domain*domain,uintn_t old,uintn_t next){
	spinlock_lock(&domain->event_lock);
	for(list*l=list_first(domain->events);l;l=list_next(l)){
		container_val(event,l,efi_domain_event,node);
		if(event->creator==old)event->creator=next;
	}
	spinlock_unlock(&domain->event_lock);
	wait_queue_wake_all(&domain->event_wait);
}

static void remove_events(efi_domain*domain,uintn_t identity,bool by_image){
	for(;;){
		efi_domain_event*found=NULL;
		spinlock_lock(&domain->event_lock);
		for(list*l=list_first(domain->events);l;l=list_next(l)){
			container_val(event,l,efi_domain_event,node);
			if((by_image?event->image:event->creator)==identity){
				found=event;
				break;
			}
		}
		if(found){
			list_obj_strip(&domain->events,&found->node);
			if(found->queued)list_obj_strip(&domain->event_notifications,&found->notify_node);
			found->queued=false;
			found->closed=true;
			domain->event_count--;
		}
		spinlock_unlock(&domain->event_lock);
		if(!found)break;
		efi_protocol_remove_event(domain,found->handle);
		efi_event_release(domain,found);
	}
	wait_queue_wake_all(&domain->event_wait);
}

void efi_events_remove_owner(efi_domain*domain,uintn_t owner){
	remove_events(domain,owner,false);
}

void efi_events_remove_image(efi_domain*domain,uintn_t image){
	remove_events(domain,image,true);
}

efi_status efi_event_check_finish(efi_domain*domain,uintn_t handle){
	if(!domain)return EFI_INVALID_PARAMETER;
	spinlock_lock(&domain->event_lock);
	efi_status status=EFI_ABORTED;
	if(efi_event_live(domain))status=check_locked(domain,handle,false);
	spinlock_unlock(&domain->event_lock);
	return status;
}
