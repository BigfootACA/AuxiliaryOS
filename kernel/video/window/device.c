/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Per-display window outputs and their clients: what a program opens on an
 * output over the bus, its window's buffer and the events it is sent.
 */

#define TAG "window-device"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<platform.h>
#include<sys/window.h>
#include<kernel/core/initdata.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/ns/capable.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/mm/vma.h>
#include<kernel/time/timer.h>
#include<kernel/interaction/display/display.h>
#include<kernel/video/window.h>
#include"device-private.h"
#include"seat-private.h"

_Static_assert(sizeof(struct window_event) == 152, "window event layout");
_Static_assert(sizeof(struct window_event_input)==120,"window input event layout");
_Static_assert(sizeof(struct window_event_stylus)==96,"window stylus event layout");
/* locks took the padding before target_frame; every other field kept its offset. */
_Static_assert(offsetof(struct window_event_input,locks)==76,"window input event lock state");
_Static_assert(offsetof(struct window_event_input,target_frame)==80,"window input event layout");
_Static_assert(offsetof(struct window_event_input,source_instance)==96,"window input source identity");
_Static_assert(sizeof(struct window_event_manager)==96,"window manager event layout");

#define WINDOW_UI_INPUT_BUDGET_NS UINT64_C(5000000000)

/* Clients past this stay out: each holds a queue of events and a window's buffer. */
#define WINDOW_CLIENT_MAX 4096U

static void window_device_reap_retired(window_device*windowdev);
static void window_device_retired_reap_work(work_struct*work);
static void window_device_retry_retired_reap(window_device*windowdev);
static void window_device_detach_reap(window_device*windowdev);

static bool window_device_retired_pending(window_device*windowdev){
	bool pending;
	uintn_t flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	pending=windowdev->retired!=NULL;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	return pending;
}

static void window_device_schedule_retired_reap(window_device*windowdev){
	if(!windowdev||windowdev->unregistering||windowdev->teardown_complete)return;
	(void)mod_delayed_work(system_wq,&windowdev->retired_reap_work,50);
}

static spinlock window_owner_lock=spinlock_initiator;
static window_client*window_owned_clients;

bool window_client_owner_alive(const window_client*client){
	const task*owner=client->owner_task;
	return !owner||(!__atomic_load_n(&owner->exiting,__ATOMIC_ACQUIRE)&&
		owner->state!=TASK_ZOMBIE&&owner->state!=TASK_DEAD);
}

bool window_client_called_by(const window_client*client,const ipcbus_kcall*call){
	pid_t tgid;
	uid_t uid;
	gid_t gid;
	if(!call)return false;
	if(!ipcbus_kcall_mm(call))
		return client->bus==ipcbus_kcall_bus(call)&&window_client_owner_alive(client);
	ipcbus_kcall_sender(call,NULL,&tgid,NULL);
	ipcbus_kcall_creds(call,&uid,&gid);
	return client->bus==ipcbus_kcall_bus(call)&&client->owner_tgid==tgid&&
		client->owner_uid==uid&&client->owner_gid==gid&&
		window_client_owner_alive(client);
}

static void window_reap_dead_owners(work_struct*work){
	(void)work;
	for(;;){
		window_client*dead=NULL;
		uintn_t flags=spinlock_lock_irqsave(&window_owner_lock);
		for(window_client*client=window_owned_clients;client;client=client->owner_next){
			if(window_client_owner_alive(client))continue;
			window_client**entry;
			for(entry=&window_owned_clients;*entry&&*entry!=client;entry=&(*entry)->owner_next);
			if(*entry){
				*entry=client->owner_next;
				client->owner_next=NULL;
				client->owner_listed=false;
				dead=client;
			}
			break;
		}
		spinlock_unlock_irqrestore(&window_owner_lock,flags);
		if(!dead)return;
		window_client_close_held(dead);
	}
}
static DECLARE_WORK(window_owner_work,window_reap_dead_owners);

static void window_client_owner_unlink(window_client*client){
	window_client**entry;
	uintn_t flags;
	bool held=false;
	if(!client)return;
	flags=spinlock_lock_irqsave(&window_owner_lock);
	if(client->owner_listed){
		for(entry=&window_owned_clients;*entry&&*entry!=client;entry=&(*entry)->owner_next);
		if(*entry){
			*entry=client->owner_next;
			client->owner_next=NULL;
		}
		client->owner_listed=false;
		held=true;
	}
	spinlock_unlock_irqrestore(&window_owner_lock,flags);
	if(held)window_client_put(client);
}

static void window_owner_exit(task_event_kind event,task*owner){
	bool found=false;
	uintn_t flags;
	if(event!=TASK_EVENT_EXIT||owner->pid!=owner->tgid)return;
	flags=spinlock_lock_irqsave(&window_owner_lock);
	for(window_client*client=window_owned_clients;client;client=client->owner_next)
		if(client->owner_task==owner){found=true;break;}
	spinlock_unlock_irqrestore(&window_owner_lock,flags);
	if(found)schedule_work(&window_owner_work);
}
REGISTER_TASK_OBSERVER(window_owner_exit);

bool window_client_get_locked(window_client*client){
	if(unlikely(!client||client->closing||client->closed))return false;
	__atomic_add_fetch(&client->users,1U,__ATOMIC_ACQUIRE);
	return true;
}

void window_client_put(window_client*client){
	if(unlikely(!client))return;
	WARN_ON(!__atomic_load_n(&client->users,__ATOMIC_RELAXED));
	__atomic_sub_fetch(&client->users,1U,__ATOMIC_RELEASE);
}

window_client*window_client_find(window_device*windowdev,uint32_t id,uint64_t bus){
	window_client*found=NULL;
	uintn_t flags;
	if(unlikely(!windowdev||!id))return NULL;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	for(window_client*client=windowdev->clients;client;client=client->next)
		if(client->id==id){
			/* Another program's client is not there for this one. */
			if(client->bus==bus&&window_client_get_locked(client))found=client;
			break;
		}
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	return found;
}

bool window_device_bus_owned(window_device*windowdev,uint64_t bus){
	uintn_t flags;
	bool owned=false;
	if(!windowdev||!bus)return false;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	for(window_client*client=windowdev->clients;client;client=client->next)
		if(client->bus==bus&&!client->closing&&!client->closed){owned=true;break;}
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	return owned;
}

static bool window_event_same_source(
	const struct window_event*previous,const struct window_event*event
){
	uint32_t source_flags=WINDOW_EVENT_HAS_SOURCE;
	bool stylus=event->type==WINDOW_EVENT_STYLUS_DOWN||
		event->type==WINDOW_EVENT_STYLUS_MOTION||
		event->type==WINDOW_EVENT_STYLUS_UP||
		event->type==WINDOW_EVENT_STYLUS_CANCEL;
	if((previous->flags&source_flags)!=(event->flags&source_flags))return false;
	if(!(event->flags&source_flags))return true;
	if(stylus)return previous->stylus.source_kind==event->stylus.source_kind;
	return previous->input.source_kind==event->input.source_kind&&
		previous->input.source_bustype==event->input.source_bustype&&
		previous->input.source_vendor==event->input.source_vendor&&
		previous->input.source_product==event->input.source_product&&
		previous->input.source_version==event->input.source_version&&
		previous->input.source_instance==event->input.source_instance&&
		previous->input.source_generation==event->input.source_generation&&
		(previous->input.source_kind!=WINDOW_INPUT_SOURCE_GAMEPAD||
			previous->input.seat_serial==event->input.seat_serial);
}

static bool window_event_should_replace(
	const struct window_event*previous,const struct window_event*event
){
	if(previous->type!=event->type)return false;
	if(event->type==WINDOW_EVENT_POINTER_MOTION||event->type==WINDOW_EVENT_POINTER_ENTER)return true;
	if(event->type==WINDOW_EVENT_STYLUS_MOTION)
		return previous->window_id==event->window_id&&
			previous->stylus.slot==event->stylus.slot&&
			window_event_same_source(previous,event);
	if(event->type!=WINDOW_EVENT_TOUCH_MOTION)return false;
	return previous->window_id==event->window_id&&
		previous->input.slot==event->input.slot&&
		window_event_same_source(previous,event);
}

bool window_event_back_cancel(const struct window_event*event){
	return event->type==WINDOW_EVENT_GESTURE&&event->gesture.action==WINDOW_GESTURE_ACTION_BACK_CANCEL;
}

static void window_client_ui_fail_closed(window_client*client);
static uint64_t window_ui_next(uint64_t value);

static bool window_event_is_input(uint32_t type){
	switch(type){
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
	case WINDOW_EVENT_KEYBOARD_KEY:
	case WINDOW_EVENT_KEYBOARD_RESET:
	case WINDOW_EVENT_POINTER_ENTER:
	case WINDOW_EVENT_POINTER_LEAVE:
	case WINDOW_EVENT_POINTER_MOTION:
	case WINDOW_EVENT_POINTER_BUTTON:
	case WINDOW_EVENT_POINTER_AXIS:
	case WINDOW_EVENT_POINTER_CANCEL:
	case WINDOW_EVENT_TOUCH_DOWN:
	case WINDOW_EVENT_TOUCH_MOTION:
	case WINDOW_EVENT_TOUCH_UP:
	case WINDOW_EVENT_TOUCH_CANCEL:
	case WINDOW_EVENT_STYLUS_DOWN:
	case WINDOW_EVENT_STYLUS_MOTION:
	case WINDOW_EVENT_STYLUS_UP:
	case WINDOW_EVENT_STYLUS_CANCEL:
		return true;
	default:return false;
	}
}

/* A focus event of the client's own, not the manager's copy of one. */
static bool window_event_is_focus(const struct window_event*event){
	return (event->type==WINDOW_EVENT_KEYBOARD_FOCUS_IN||event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT)&&
		!(event->flags&WINDOW_EVENT_GLOBAL);
}

static bool window_event_reset_protected(const struct window_event*event){
	uint32_t region;
	if(!event)return false;
	switch(event->type){
	case WINDOW_EVENT_MANAGER_ADDED:
	case WINDOW_EVENT_MANAGER_REMOVED:
	case WINDOW_EVENT_MANAGER_CHANGED:
	case WINDOW_EVENT_MANAGER_CLAIM_RELEASED:
	case WINDOW_EVENT_COMMIT_DONE:
	case WINDOW_EVENT_FIRMWARE_RETIRED:
		return true;
	default:break;
	}
	/* A pen event keeps its region elsewhere in the union. */
	region=WINDOW_EVENT_IS_STYLUS(event->type)?event->stylus.region:event->input.region;
	return (region&(
		WINDOW_INPUT_REGION_BORDER_LEFT|WINDOW_INPUT_REGION_BORDER_RIGHT|
		WINDOW_INPUT_REGION_BORDER_TOP|WINDOW_INPUT_REGION_BORDER_BOTTOM))!=0;
}

static void window_client_drop_reset_victim(window_client*client){
	unsigned offset;
	bool found=false;
	if(!client||client->event_count<WINDOW_EVENT_QUEUE_SIZE)return;
	for(offset=0;offset<client->event_count;offset++){
		unsigned index=(client->event_tail+offset)%WINDOW_EVENT_QUEUE_SIZE;
		if(!window_event_reset_protected(&client->events[index])){
			found=true;
			break;
		}
	}
	/* RESET is itself the terminal guarantee; if every slot is protected,
	 * evict the oldest one rather than dropping RESET. */
	if(!found)offset=0;
	for(;offset+1U<client->event_count;offset++){
		unsigned from=(client->event_tail+offset+1U)%WINDOW_EVENT_QUEUE_SIZE;
		unsigned to=(client->event_tail+offset)%WINDOW_EVENT_QUEUE_SIZE;
		client->events[to]=client->events[from];
	}
	client->event_count--;
	client->event_overflow=true;
}

/* What the seat said last of the focus, if that is news to the client and it may hear it now. */
static bool window_client_focus_news_locked(window_client*client,struct window_event*event){
	bool focused=client->focus_event.type==WINDOW_EVENT_KEYBOARD_FOCUS_IN;
	if(client->closed||!client->focus_event.type||focused==client->focus_heard)return false;
	if(focused&&client->activity&&!window_activity_accepts_input(client->activity))return false;
	*event=client->focus_event;
	event->cookie=client->activity?client->activity_revision:0;
	event->serial=++client->next_serial;
	return true;
}

static int window_client_send_events(window_client*client,const struct window_event*events,size_t count){
	ipcbus_writer writer;
	const void*data;
	size_t length;
	int r;
#ifdef CONFIG_FULL_SELFTEST
	if(client->event_test_send_error){
		client->event_test_sends_failed++;
		return client->event_test_send_error;
	}
#endif
	/* A missing event hint is recovered from UiProbe. */
	if(!client->device||!client->device->events)return 0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"client");
	ipcbus_write_int(&writer,client->id);
	ipcbus_write_key(&writer,"events");
	ipcbus_write_blob(&writer,events,count*sizeof(*events));
	ipcbus_write_map_end(&writer);
	r=ipcbus_writer_finish(&writer,&data,&length);
	if(!r)r=ipcbus_kchannel_send_to(client->device->events,client->bus,data,length);
	ipcbus_writer_fini(&writer);
	return r;
}

/*
 * The client got none of these events. The next one it gets says so, and what
 * it missed of the focus goes with it. Nothing is sent again for this alone:
 * what failed may well fail again.
 */
static void window_client_events_lost(
	window_client*client,const struct window_event*events,size_t count,bool focus_heard
){
	spinlock_lock(&client->event_lock);
	client->event_overflow=true;
	client->focus_heard=focus_heard;
	for(size_t index=0;index<count;index++)
		if(events[index].type==WINDOW_EVENT_FRAME_OPPORTUNITY||(events[index].flags&WINDOW_EVENT_FRAME_LOST))
			client->event_frame_lost=true;
	spinlock_unlock(&client->event_lock);
}

/*
 * Events reach the client's bus from a work, as sending may sleep and they
 * are queued from input paths that hold spinlocks. Whatever piled up goes
 * in one message; a pointer moving again meanwhile replaces its last move.
 */
static void window_client_event_work(work_struct*work){
	window_client*client=container_of(work,window_client,event_work);
	struct window_event*batch;
	size_t count=0;
	bool property_failed=false,focus_heard=false;
#ifdef CONFIG_SELFTEST
	if(client->device&&__atomic_load_n(&client->device->test_events_paused,__ATOMIC_ACQUIRE))return;
#endif
	/* One more than the queue holds, for the focus. */
	if((batch=malloc(sizeof(client->events)+sizeof(*batch)))){
		/* Serialize the event drain and send with activity transitions. */
		mutex_lock_uninterruptible(&client->control_lock);
		spinlock_lock(&client->event_lock);
		focus_heard=client->focus_heard;
		while(client->event_count){
			struct window_event event=client->events[client->event_tail];
			client->event_tail=(client->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE;
			client->event_count--;
			if(client->activity&&!(event.flags&WINDOW_EVENT_GLOBAL)&&event.cookie&&
				event.cookie!=client->activity_revision&&window_event_is_input(event.type))continue;
			/* One that was queued for a window gone since says nothing of the next. */
			if(window_event_is_focus(&event)&&client->win&&event.window_id==client->window_id)
				client->focus_heard=event.type==WINDOW_EVENT_KEYBOARD_FOCUS_IN;
			batch[count++]=event;
		}
		/* The full queue may have lost it, and no change of the activity need follow. */
		if(window_client_focus_news_locked(client,&batch[count])){
			client->focus_heard=batch[count].type==WINDOW_EVENT_KEYBOARD_FOCUS_IN;
			count++;
		}
		if(count&&client->event_frame_lost){
			batch[0].flags|=WINDOW_EVENT_FRAME_LOST;
			client->event_frame_lost=false;
		}
		/* Set still when a send failed after these were queued, or only the focus is to go. */
		if(count&&client->event_overflow){
			batch[0].flags|=WINDOW_EVENT_OVERFLOW;
			client->event_overflow=false;
		}
		spinlock_unlock(&client->event_lock);
		if(count&&window_client_send_events(client,batch,count))
			window_client_events_lost(client,batch,count,focus_heard);
		mutex_unlock(&client->control_lock);
	}
	if(client->ui_probe_property){
		bool notify;
		uint64_t attachment,revision,serial,due;
		uint32_t state;
		ipcbus_writer state_writer;
		const void*state_data;
		size_t state_length;
		spinlock_lock(&client->event_lock);
		notify=client->ui_notify_pending;
		client->ui_notify_pending=false;
		attachment=client->ui_attachment;
		revision=client->ui_revision;
		serial=client->ui_serial;
		due=client->ui_due_ns;
		state=client->ui_state;
		spinlock_unlock(&client->event_lock);
		if(notify){
			int property_error;
			ipcbus_writer_init(&state_writer,NULL,0);
			ipcbus_write_map_begin(&state_writer);
			ipcbus_write_key(&state_writer,"attachment");
			ipcbus_write_int(&state_writer,(int64_t)attachment);
			ipcbus_write_key(&state_writer,"revision");
			ipcbus_write_int(&state_writer,(int64_t)revision);
			ipcbus_write_key(&state_writer,"serial");
			ipcbus_write_int(&state_writer,(int64_t)serial);
			ipcbus_write_key(&state_writer,"dueNs");
			ipcbus_write_int(&state_writer,(int64_t)due);
			ipcbus_write_key(&state_writer,"state");
			ipcbus_write_int(&state_writer,(int64_t)state);
			ipcbus_write_map_end(&state_writer);
			property_error=ipcbus_writer_finish(&state_writer,&state_data,&state_length);
#ifdef CONFIG_FULL_SELFTEST
			if(!property_error&&client->ui_test_property_error)
				property_error=client->ui_test_property_error;
			else
#endif
			if(!property_error)property_error=ipcbus_kproperty_set(
				client->ui_probe_property,state_data,state_length
			);
			if(property_error)
				property_failed=true;
			ipcbus_writer_fini(&state_writer);
		}
	}
	if(property_failed)window_client_ui_fail_closed(client);
	free(batch);
}

uint64_t window_ui_now_ns(void){
	timespec now;
	if(kernel_clock_gettime(CLOCK_MONOTONIC,&now)!=0)return 0;
	if(now.tv_sec<0||(uint64_t)now.tv_sec>UINT64_MAX/1000000000U)return 0;
	return (uint64_t)now.tv_sec*1000000000U+(uint64_t)now.tv_nsec;
}

static uint64_t window_ui_next(uint64_t value){
	value++;
	return value?value:1;
}

/* Serialize every enqueue with close publishing client->closed. */
#ifdef CONFIG_FULL_SELFTEST
static window_client_test_hook window_schedule_test_hook;

void window_client_set_schedule_test_hook(window_client_test_hook hook){
	window_schedule_test_hook=hook;
}
#endif

static void window_client_schedule_events_locked(window_client*client){
#ifdef CONFIG_FULL_SELFTEST
	if(window_schedule_test_hook)window_schedule_test_hook(client);
#endif
	if(!client->closed&&client->device&&client->device->events)
		(void)queue_work(system_wq,&client->event_work);
}

static void window_client_ui_fail_closed(window_client*client){
	struct window_event progress;
	bool changed=false;
	if(!client||!client->device)return;
	spinlock_lock(&client->event_lock);
	client->ui_budget_ns=0;
	if(client->ui_state==WINDOW_UI_PROBE_PENDING){
		client->ui_revision=window_ui_next(client->ui_revision);
		client->ui_due_ns=0;
		client->ui_state=WINDOW_UI_PROBE_CANCELLED;
		changed=true;
	}
	client->ui_notify_pending=false;
	progress=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_MANAGER_UI_PROGRESS,
		.window_id=client->window_id,
		.ui={.attachment=client->ui_attachment,.serial=client->ui_serial,
			.revision=client->ui_revision},
	};
	spinlock_unlock(&client->event_lock);
	if(changed)window_device_manager_emit(client->device,&progress);
}

void window_client_ui_notify(window_client*client){
	if(!client||!client->device)return;
	struct window_event progress;
	spinlock_lock(&client->event_lock);
	if(client->closed){
		spinlock_unlock(&client->event_lock);
		return;
	}
	client->ui_notify_pending=true;
	progress=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_MANAGER_UI_PROGRESS,
		.window_id=client->window_id,
		.ui={.attachment=client->ui_attachment,.serial=client->ui_serial,
			.revision=client->ui_revision},
	};
	if(client->ui_probe_property)(void)queue_work(system_wq,&client->event_work);
	spinlock_unlock(&client->event_lock);
	window_device_manager_emit(client->device,&progress);
}

static bool window_client_ui_eligible(const struct window_event*event){
	if(!event)return false;
	if(event->type==WINDOW_EVENT_TOUCH_DOWN||event->type==WINDOW_EVENT_STYLUS_DOWN)
		return true;
	if(event->type==WINDOW_EVENT_KEYBOARD_KEY||event->type==WINDOW_EVENT_POINTER_BUTTON)
		return event->input.input_type==EV_KEY&&event->input.input_value==1;
	return false;
}

static void window_client_drop_oldest_event_locked(window_client*client){
	if(client->events[client->event_tail].type==WINDOW_EVENT_FRAME_OPPORTUNITY)
		client->event_frame_lost=true;
	client->event_tail=(client->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE;
	client->event_count--;
	client->event_overflow=true;
}

/* Takes no lock but the client's own; a caller told it armed a probe owes window_client_ui_notify. */
bool window_client_queue_input_event_armed(
	window_client*client,const struct window_event*source,bool reset,bool*probe_armed
){
	struct window_event event,probe={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_UI_PROBE,
	};
	uint64_t now,due=0;
	bool armed=false;
	unsigned index;
	bool overflow=false;
	*probe_armed=false;
	if(unlikely(!client||!source))return false;
	event=*source;
	now=window_ui_now_ns();
	spinlock_lock(&client->event_lock);
	if(unlikely(client->closed)){spinlock_unlock(&client->event_lock);return false;}
	if(window_event_is_focus(&event))client->focus_event=event;
	if(client->activity&&!window_activity_accepts_input(client->activity)&&!reset){
		spinlock_unlock(&client->event_lock);
		return false;
	}
	/* Only the targeted seat packet carries the activity epoch. */
	event.cookie=client->activity?client->activity_revision:0;
	if(!client->ui_budget_ns&&client->ui_monitor_budget_ns)
		client->ui_budget_ns=client->ui_monitor_budget_ns;
	event.serial=++client->next_serial;
	if(client->event_count){
		unsigned last=(client->event_tail+client->event_count-1U)%WINDOW_EVENT_QUEUE_SIZE;
		if(window_event_should_replace(&client->events[last],&event)){
			client->events[last]=event;
			window_client_schedule_events_locked(client);
			spinlock_unlock(&client->event_lock);
			return true;
		}
	}
	if(window_client_ui_eligible(&event)&&client->ui_budget_ns&&
		client->ui_state!=WINDOW_UI_PROBE_PENDING&&now){
		due=now>UINT64_MAX-client->ui_budget_ns?UINT64_MAX:now+client->ui_budget_ns;
		client->ui_serial=event.serial;
		client->ui_revision=window_ui_next(client->ui_revision);
		client->ui_due_ns=due;
		client->ui_state=WINDOW_UI_PROBE_PENDING;
		event.input.ui_expires_ns=due;
		armed=true;
	}else if(window_client_ui_eligible(&event)&&
		client->ui_state==WINDOW_UI_PROBE_PENDING){
		/* Independent input keeps the original absolute deadline. */
		event.input.ui_expires_ns=client->ui_due_ns;
	}
	if(client->event_count==WINDOW_EVENT_QUEUE_SIZE){
		window_client_drop_oldest_event_locked(client);
		overflow=true;
	}
	if(client->event_overflow){event.flags|=WINDOW_EVENT_OVERFLOW;client->event_overflow=false;}
	index=(client->event_tail+client->event_count)%WINDOW_EVENT_QUEUE_SIZE;
	client->events[index]=event;
	client->event_count++;
	if(armed){
		probe.window_id=client->window_id;
		probe.serial=++client->next_serial;
		probe.ui=(struct window_event_ui){
			.attachment=client->ui_attachment,
			.serial=client->ui_serial,
			.revision=client->ui_revision,
		};
		if(client->event_count==WINDOW_EVENT_QUEUE_SIZE){
			window_client_drop_oldest_event_locked(client);
			overflow=true;
		}
		if(client->event_overflow){probe.flags|=WINDOW_EVENT_OVERFLOW;client->event_overflow=false;}
		index=(client->event_tail+client->event_count)%WINDOW_EVENT_QUEUE_SIZE;
		client->events[index]=probe;
		client->event_count++;
	}
	window_client_schedule_events_locked(client);
	spinlock_unlock(&client->event_lock);
	*probe_armed=armed;
	return !overflow;
}

void window_client_ui_cancel(window_client*client){
	bool changed=false;
	uint64_t now=window_ui_now_ns();
	if(!client)return;
	spinlock_lock(&client->event_lock);
	if (client->ui_state == WINDOW_UI_PROBE_PENDING) {
		if (!client->ui_budget_ns) {
			spinlock_unlock(&client->event_lock);
			return;
		}
		if(client->ui_due_ns&&(!now||now>=client->ui_due_ns)){
			spinlock_unlock(&client->event_lock);
			return;
		}
		client->ui_revision=window_ui_next(client->ui_revision);
		client->ui_due_ns=0;
		client->ui_state=WINDOW_UI_PROBE_CANCELLED;
		changed=true;
	}
	spinlock_unlock(&client->event_lock);
	if(changed)window_client_ui_notify(client);
}

void window_client_ui_revoke(window_client*client){
	bool changed=false;
	if(!client)return;
	spinlock_lock(&client->event_lock);
	if(client->ui_state==WINDOW_UI_PROBE_PENDING){
		client->ui_revision=window_ui_next(client->ui_revision);
		client->ui_due_ns=0;
		client->ui_state=WINDOW_UI_PROBE_CANCELLED;
		changed=true;
	}
	spinlock_unlock(&client->event_lock);
	if(changed)window_client_ui_notify(client);
}

bool window_client_ui_expired(const window_client*client,uint64_t now_ns){
	bool expired=false;
	if(!client)return false;
	spinlock_lock((spinlock*)&client->event_lock);
	expired=client->ui_state==WINDOW_UI_PROBE_PENDING&&client->ui_due_ns&&
		now_ns>=client->ui_due_ns;
	spinlock_unlock((spinlock*)&client->event_lock);
	return expired;
}

static int window_client_ui_authorized(window_request*request,window_client*client){
	pid_t pid=0,tgid=0,sid=0;
	mm_struct*mm;
	if(!request||!client||!client->ui_task)return EACCES;
	ipcbus_kcall_sender(request->call,&pid,&tgid,&sid);
	(void)sid;
	mm=ipcbus_kcall_mm(request->call);
	if(pid!=client->owner_pid||tgid!=client->owner_tgid||pid!=tgid||!mm||mm->id!=client->ui_mm_id||
		!client->ui_mm_id||client->ui_instance!=task_instance(client->ui_task))return EACCES;
	return 0;
}

int window_client_ui_checkpoint(window_request*request){
	window_client*client=request?request->client:NULL;
	uint64_t attachment,serial,revision;
	bool notify=false;
	int r;
	if(!client)return EBADF;
	if((r=window_client_ui_authorized(request,client))!=0)return r;
	if((r=window_arg_require(window_arg_uint(request,"attachment",UINT64_MAX,&attachment)))!=0)return r;
	if((r=window_arg_require(window_arg_uint(request,"serial",UINT64_MAX,&serial)))!=0)return r;
	spinlock_lock(&client->event_lock);
	if(attachment!=client->ui_attachment||serial!=client->ui_serial)r=ESTALE;
	else if(client->ui_state==WINDOW_UI_PROBE_PENDING){
		client->ui_due_ns=0;
		client->ui_state=WINDOW_UI_PROBE_ACKED;
		notify=true;
	}else if(client->ui_state!=WINDOW_UI_PROBE_ACKED)r=ESTALE;
	if(!r)revision=client->ui_revision;
	spinlock_unlock(&client->event_lock);
	if(r)return r;
	window_reply_uint(request,"revision",revision);
	if(notify)window_client_ui_notify(client);
	return 0;
}

int window_method_ui_checkpoint(window_request*request){
	return window_client_ui_checkpoint(request);
}

int window_method_ui_probe(window_request*request){
	if(!request||!request->client)return EBADF;
	window_reply_ui_probe_direct(request,request->client);
	return 0;
}

int window_client_ui_probe_read(
	ipcbus_writer*w,const ipcbus_kread*read,void*private
){
	window_client*client=private;
	uint64_t attachment,revision,serial,due;
	uint32_t state;
	if(!w||!read||!client)return EACCES;
	spinlock_lock(&client->event_lock);
	attachment=client->ui_attachment;
	revision=client->ui_revision;
	serial=client->ui_serial;
	due=client->ui_due_ns;
	state=client->ui_state;
	spinlock_unlock(&client->event_lock);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"attachment");ipcbus_write_int(w,(int64_t)attachment);
	ipcbus_write_key(w,"revision");ipcbus_write_int(w,(int64_t)revision);
	ipcbus_write_key(w,"serial");ipcbus_write_int(w,(int64_t)serial);
	ipcbus_write_key(w,"dueNs");ipcbus_write_int(w,(int64_t)due);
	ipcbus_write_key(w,"state");ipcbus_write_int(w,(int64_t)state);
	ipcbus_write_map_end(w);
	return 0;
}

int window_client_ui_enable(window_client*client,bool enable){
	if(!client)return EINVAL;
	spinlock_lock(&client->event_lock);
	if(client->closed){
		spinlock_unlock(&client->event_lock);
		return ENODEV;
	}
	client->ui_monitor_budget_ns=enable&&client->ui_task?WINDOW_UI_INPUT_BUDGET_NS:0;
	client->ui_budget_ns=client->ui_monitor_budget_ns;
	spinlock_unlock(&client->event_lock);
	return 0;
}
/* Whether the event is in the queue, be it at the cost of the oldest one there, which overflowed says. */
bool window_client_queue_event_data_taken(
	window_client*client,const struct window_event*source,bool*overflowed
){
	struct window_event event;
	unsigned index;
	*overflowed=false;
	if(unlikely(!client||!source))return false;
	event=*source;
	spinlock_lock(&client->event_lock);
	if(unlikely(client->closed)){
		spinlock_unlock(&client->event_lock);
		return false;
	}
	if(source->type==WINDOW_EVENT_IME_KEY&&client->event_count==WINDOW_EVENT_QUEUE_SIZE){
		spinlock_unlock(&client->event_lock);
		return false;
	}
	if(client->event_count&&client->events[client->event_tail].type==WINDOW_EVENT_GESTURE&&
		client->events[client->event_tail].gesture.kind==WINDOW_SEAT_GESTURE_RESET&&
		source->type!=WINDOW_EVENT_GESTURE){
		spinlock_unlock(&client->event_lock);
		return false;
	}
	event.serial=++client->next_serial;
	/*
	 * RESET fences passed input from replay. Keep it queued behind existing
	 * manager and border events.
	 */
	if(source->type==WINDOW_EVENT_GESTURE&&
		source->gesture.kind==WINDOW_SEAT_GESTURE_RESET){
		window_client_drop_reset_victim(client);
		if(client->event_overflow){
			event.flags|=WINDOW_EVENT_OVERFLOW;
			client->event_overflow=false;
		}
		index=(client->event_tail+client->event_count)%WINDOW_EVENT_QUEUE_SIZE;
		client->events[index]=event;
		client->event_count++;
		window_client_schedule_events_locked(client);
		spinlock_unlock(&client->event_lock);
		return true;
	}
	if(client->event_count){
		unsigned last=(client->event_tail+client->event_count-1U)%WINDOW_EVENT_QUEUE_SIZE;
		if(window_event_should_replace(&client->events[last],&event)){
			client->events[last]=event;
			window_client_schedule_events_locked(client);
			spinlock_unlock(&client->event_lock);
			return true;
		}
	}
	if(unlikely(client->event_count==WINDOW_EVENT_QUEUE_SIZE)){
		if(client->events[client->event_tail].type==WINDOW_EVENT_GESTURE&&
			client->events[client->event_tail].gesture.kind==WINDOW_SEAT_GESTURE_RESET){
			unsigned next=(client->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE;
			struct window_event reset=client->events[client->event_tail];
			if(!window_event_back_cancel(source)){
				spinlock_unlock(&client->event_lock);
				return false;
			}
			/* RESET ends the manager's stream, not a back gesture in a window: the one behind it makes room. */
			client->events[client->event_tail]=client->events[next];
			client->events[next]=reset;
		}
		window_client_drop_oldest_event_locked(client);
		*overflowed=true;
	}
	if(client->event_overflow){
		event.flags|=WINDOW_EVENT_OVERFLOW;
		client->event_overflow=false;
	}
	index=(client->event_tail+client->event_count)%WINDOW_EVENT_QUEUE_SIZE;
	client->events[index]=event;
	client->event_count++;
	window_client_schedule_events_locked(client);
	spinlock_unlock(&client->event_lock);
	return true;
}

bool window_client_queue_event_data_checked(
	window_client*client,const struct window_event*source
){
	bool overflowed;
	return window_client_queue_event_data_taken(client,source,&overflowed)&&!overflowed;
}

/* Takes the client's own input, or only its focus events, back out of the queue. */
static void window_client_take_back_locked(window_client*client,bool focus_only){
	unsigned kept=0;
	for(unsigned i=0;i<client->event_count;i++){
		const struct window_event*event=&client->events[(client->event_tail+i)%WINDOW_EVENT_QUEUE_SIZE];
		if(focus_only?window_event_is_focus(event):
			window_event_is_input(event->type)&&!(event->flags&WINDOW_EVENT_GLOBAL))continue;
		client->events[(client->event_tail+kept)%WINDOW_EVENT_QUEUE_SIZE]=*event;
		kept++;
	}
	client->event_count=kept;
}

void window_client_drop_input_events(window_client*client){
	if(!client)return;
	spinlock_lock(&client->event_lock);
	window_client_take_back_locked(client,false);
	window_client_schedule_events_locked(client);
	spinlock_unlock(&client->event_lock);
}

/*
 * The manager moves the focus before it resumes the window that gets it and
 * pauses the one that had it, so either may miss the event for it. Once the
 * activity changed, tell the client what the seat said last, if that is news.
 * An event the full queue lost is news still: only sent ones count as heard.
 */
void window_client_settle_focus(window_client*client){
	struct window_event event;
	spinlock_lock(&client->event_lock);
	window_client_take_back_locked(client,true);
	if(window_client_focus_news_locked(client,&event)){
		if(client->event_count==WINDOW_EVENT_QUEUE_SIZE)window_client_drop_oldest_event_locked(client);
		if(client->event_overflow){event.flags|=WINDOW_EVENT_OVERFLOW;client->event_overflow=false;}
		client->events[(client->event_tail+client->event_count)%WINDOW_EVENT_QUEUE_SIZE]=event;
		client->event_count++;
		window_client_schedule_events_locked(client);
	}
	spinlock_unlock(&client->event_lock);
}

void window_client_queue_event_data(window_client*client,const struct window_event*source){
	(void)window_client_queue_event_data_checked(client,source);
}

void window_client_queue_event(
	window_client*client,uint32_t type,uint32_t flags,uint64_t cookie,uint64_t frame
){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=type,
		.flags=flags,
		.window_id=client?client->window_id:WINDOW_UAPI_ID_AUTO,
		.cookie=cookie,
		.frame=frame,
	};
	window_info info;
	if(unlikely(!client))return;
	if(type==WINDOW_EVENT_CONFIGURE&&window_client_fill_info(client,&info,NULL)==0){
		event.window_id=info.config.id;
		event.x=info.config.x,event.y=info.config.y;
		event.width=(uint32_t)info.config.width,event.height=(uint32_t)info.config.height;
		event.frame=info.frame;
	}
	window_client_queue_event_data(client,&event);
}

int window_client_queue_configure(window_client*client,uint64_t cookie,uint32_t flags){
	if(unlikely(flags&~WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED))RET(EINVAL);
	window_client_queue_event(client,WINDOW_EVENT_CONFIGURE,flags,cookie,0);
	return 0;
}

void window_client_bind_surface(window_client*client,uint32_t id){
	window_device*windowdev=client?client->device:NULL;
	uintn_t flags;
	if(unlikely(!windowdev))return;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	client->window_id=id;
	client->has_window=true;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
}

void window_client_unbind_surface(window_client*client){
	window_device*windowdev=client?client->device:NULL;
	uintn_t flags;
	if(unlikely(!windowdev))return;
	window_client_ui_revoke(client);
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	client->has_window=false;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	window_device_ime_revoke_client(client);
}

int window_staging_alloc(
	size_t width,size_t height,color_format format,size_t minimum_map,bool uncached,window_staging*result
){
	size_t bytes,stride,size,map_size;
	int r;
	if(unlikely(!result||!width||!height))RET(EINVAL);
	memzero(result,sizeof(*result));
	bytes=color_format_bytes(format);
	if(unlikely(!bytes||width>SIZE_MAX/bytes))RET(EOVERFLOW);
	stride=width*bytes;
	if(unlikely(height>SIZE_MAX/stride))RET(EOVERFLOW);
	size=height*stride;
	if(unlikely(size>SIZE_MAX-(PAGE_SIZE-1)))RET(EOVERFLOW);
	map_size=MAX(round_up(size,PAGE_SIZE),minimum_map);
	/*
	 * Sealed against changing size, as the bus shares only memory that
	 * cannot shrink under its readers, and kept mapped here for drawing.
	 */
	r=uncached?shmem_file_create_uncached("window",map_size,FILE_READ|FILE_WRITE,&result->memfd):
		shmem_file_create("window",map_size,FILE_READ|FILE_WRITE,&result->memfd);
	if(r==ENOTSUP&&uncached)r=shmem_file_create("window",map_size,FILE_READ|FILE_WRITE,&result->memfd);
	if(r)return r;
	shmem_allow_sealing(result->memfd);
	if((r=shmem_add_seals(result->memfd,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW))!=0){
		file_unref(result->memfd);
		memzero(result,sizeof(*result));
		return r;
	}
	result->buffer_size=size,result->map_size=map_size;
	result->width=width,result->height=height,result->stride=stride;
	result->format=format;
	ipcbus_kshm shm={.file=result->memfd,.size=map_size,.writable=true};
	r=width<=UINT32_MAX&&height<=UINT32_MAX?
		gfx_bo_import(&shm,width,height,stride,format,&result->bo):EOVERFLOW;
	if(!r){
		/* gfx_bo_import already owns one complete kernel mapping.  Reuse it
		 * instead of mapping the same full-screen buffer a second time. */
		result->buffer=result->bo->cpu;
	}else if((r==ENOTSUP||r==EOVERFLOW)&&!file_mapping_uncached(result->memfd))
		r=shmem_kmap(result->memfd,0,map_size,true,&result->mapping,&result->buffer);
	if(r){
		window_staging_free(result);
		return r;
	}
	return 0;
}

int window_client_upload(window_client*client,const area*dirty){
	return client->staging.bo?window_upload_bo(client->win,client->staging.bo,dirty):
		window_upload(client->win,client->staging.buffer,client->staging.buffer_size,client->staging.stride,dirty);
}

void window_staging_free(window_staging*staging){
	if(unlikely(!staging))return;
	gfx_bo_put(staging->bo);
	if(staging->mapping)shmem_kunmap(staging->mapping);
	if(staging->memfd)file_unref(staging->memfd);
	memzero(staging,sizeof(*staging));
}

void window_client_staging_settled(window_client*client){
	if(client&&client->retired_staging.memfd)window_staging_free(&client->retired_staging);
}

int window_client_destroy_surface(window_client*client,bool event){
	struct window_event manager_event;
	bool notify=false;
	int r=0;
	if(unlikely(!client))RET(EINVAL);
	window_eink_cancel_client(client->device,client);
	if(client->win){
		if((r=window_client_activity_finish(client))!=0)return r;
		notify=window_device_manager_snapshot_event(
			client,WINDOW_EVENT_MANAGER_REMOVED,&manager_event
		)==0;
		window_client_unbind_surface(client);
		do{
			r=window_destroy(client->win);
			if(r==EBUSY&&sched_is_enabled())task_yield();
		}while(r==EBUSY&&sched_is_enabled());
		if(r&&r!=ENODEV){
			window_client_bind_surface(client,client->window_id);
			return r;
		}
		client->win=NULL;
		client->secure_input=false;
		spinlock_lock(&client->event_lock);
		/* The focus of a window that is gone is no news. */
		window_client_take_back_locked(client,true);
		client->focus_event.type=0;
		client->focus_heard=false;
		spinlock_unlock(&client->event_lock);
		window_device_accessibility_destroy(client,event);
	}
	/*
	 * The client may be drawing into its mapping still; it keeps its own
	 * pages, and only this side's mapping and reference go.
	 */
	window_staging_free(&client->staging);
	window_staging_free(&client->retired_staging);
	client->role=WINDOW_ROLE_NONE;
	if(notify)window_device_manager_emit(client->device,&manager_event);
	if(event)window_client_queue_event(client,WINDOW_EVENT_DESTROYED,0,0,0);
	return 0;
}

void window_client_init(window_client*client,window_device*windowdev){
	memzero(client,sizeof(*client));
	mutex_init(&client->control_lock,"window-control");
	mutex_init(&client->frame_lock,"window-frame");
	spinlock_init(&client->event_lock);
	INIT_WORK(&client->event_work,window_client_event_work);
	client->device=windowdev;
	client->window_id=WINDOW_UAPI_ID_AUTO;
	client->ui_budget_ns=0;
	client->ui_state=WINDOW_UI_PROBE_IDLE;
	strlcpy(client->title,"application",sizeof(client->title));
	client->application[0]=0;
}

/* The bus that opened a client closed: the client goes with it. */
static void window_client_bus_gone(uint64_t bus,void*priv){
	(void)bus;
	window_client_close(priv);
}

/* Who opened the client, as the call that opened it says: what a gate of its methods reads, and the process cannot change. */
void window_client_set_owner(
	window_client*client,int32_t pid,int32_t tgid,uid_t uid,gid_t gid,uint8_t role,const ipcbus_kcall*call
){
	client->owner_pid=pid;
	client->owner_uid=uid;
	client->owner_gid=gid;
	client->owner_role=role;
	client->owner_full_admin=ipcbus_kcall_full_admin(call,NS_CAP_SYS_ADMIN);
	client->owner_tgid=tgid;
}

int window_client_create(
	window_device*windowdev,uint64_t bus,int32_t pid,int32_t tgid,uid_t uid,gid_t gid,
	uint8_t role,ipcbus_kcall*call,window_client**result
){
	window_client*client;
	pid_t sid=0;
	uintn_t flags;
	int r;
	if(unlikely(!windowdev||!bus||!result))RET(EINVAL);
	*result=NULL;
	if((r=mutex_lock(&windowdev->lock))!=0)return r;
	if(unlikely(!windowdev->registered||windowdev->unregistering||windowdev->teardown_complete))r=ENODEV;
	else if(windowdev->client_count>=WINDOW_CLIENT_MAX)r=EMFILE;
	else windowdev->client_count++;
	mutex_unlock(&windowdev->lock);
	if(r)return r;
	if(unlikely(!(client=zalloc(sizeof(*client))))){
		(void)mutex_lock_uninterruptible(&windowdev->lock);
		windowdev->client_count--;
		mutex_unlock(&windowdev->lock);
		RET(ENOMEM);
	}
	window_client_init(client,windowdev);
	if(call)ipcbus_kcall_sender(call,NULL,NULL,&sid);
	client->bus=bus;
	window_client_set_owner(client,pid,tgid,uid,gid,role,call);
	client->owner_sid=sid;
	client->ui_task=pid==tgid?task_find_get(pid):NULL;
	if(client->ui_task){
		if(client->ui_task->pid!=client->ui_task->tgid){
			task_put(client->ui_task);
			client->ui_task=NULL;
		}else{
			if(client->ui_task->mm)client->ui_mm_id=client->ui_task->mm->id;
			client->ui_instance=task_instance(client->ui_task);
		}
	}
	if(!client->ui_task)client->ui_budget_ns=0;
	client->gesture_exclusion_revision=1;
	client->gesture_exclusion_epoch=0;
	client->navigation_revision=1;
	client->navigation_epoch=0;
	client->navigation_handle_visible=true;
	client->capabilities=0;
	client->users=call?1:0;
	if(call&&(r=window_client_watch(client,call)))goto fail;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	if(client->closing||!window_client_owner_alive(client)){
		spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
		r=ESRCH;
		goto fail;
	}
	/* Ids come back only after every other one was used. */
	do client->id=++windowdev->next_client_id;
	while(!client->id);
	client->gesture_exclusion_epoch=client->id;
	client->navigation_epoch=client->id;
	do client->ui_attachment=++windowdev->next_ui_attachment;
	while(!client->ui_attachment);
	if(snprintf(client->ui_probe_path,sizeof(client->ui_probe_path),
		"%s/client-%u",windowdev->path,client->id)<0||
		strlen(client->ui_probe_path)>=sizeof(client->ui_probe_path)){
		spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
		r=ENAMETOOLONG;
		goto fail;
	}
	client->birth=++windowdev->next_window_birth;
	if(!client->birth)client->birth=++windowdev->next_window_birth;
	client->next=windowdev->clients;
	windowdev->clients=client;
	client->listed=true;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	if(windowdev->path[0]){
		if((r=ipcbus_kproperty_create_lazy_bus(client->ui_probe_path,"UiProbe",
			IPCBUS_PROP_READONLY,0444,client->bus,NULL,window_client_ui_probe_read,client,
			&client->ui_probe_property))!=0)goto fail;
	}
	*result=client;
	return 0;

fail:
	if(__atomic_load_n(&client->users,__ATOMIC_ACQUIRE))
		window_client_close_owned(client);
	else
		window_client_close(client);
	return r;
}

int window_client_watch(window_client*client,ipcbus_kcall*call){
	task*owner;
	uintn_t flags;
	int r;
	if(unlikely(!client||!call))RET(EINVAL);
	if(!ipcbus_kcall_mm(call))
		return ipcbus_kcall_watch_bus(call,window_client_bus_gone,client,&client->watch);
	if(!(owner=task_find_get(client->owner_tgid)))RET(ESRCH);
	if(owner->mm!=ipcbus_kcall_mm(call)){task_put(owner);RET(ESRCH);}
	client->owner_task=owner;
	if((r=ipcbus_kcall_watch_bus(call,window_client_bus_gone,client,&client->watch)))return r;
	flags=spinlock_lock_irqsave(&window_owner_lock);
	if(!window_client_owner_alive(client))r=ESRCH;
	else{
		client->owner_next=window_owned_clients;
		window_owned_clients=client;
		client->owner_listed=true;
		__atomic_add_fetch(&client->users,1U,__ATOMIC_ACQUIRE);
	}
	spinlock_unlock_irqrestore(&window_owner_lock,flags);
	return r;
}

static void window_client_free(window_client*client){
	window_device*windowdev=client->device;
	bool release;
	/* Both immediate close and retired teardown reach here outside control_lock. */
	(void)cancel_work_sync(&client->event_work);
#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
	if(client->close_test_check)client->close_test_check(client);
#endif
	if(client->frame_listening)display_frame_unlisten(&client->frame_listener);
	if(client->frame_clock_property)ipcbus_kproperty_destroy(client->frame_clock_property);
	if(client->activity_property)ipcbus_kproperty_destroy(client->activity_property);
	if(client->ui_probe_property)ipcbus_kproperty_destroy(client->ui_probe_property);
	if(client->ui_task)task_put(client->ui_task);
	free(client->activity_history);
	task_put(client->owner_task);
	free(client);
	(void)mutex_lock_uninterruptible(&windowdev->lock);
	WARN_ON(!windowdev->client_count);
	if(windowdev->client_count)windowdev->client_count--;
	release=windowdev->teardown_complete&&!windowdev->client_count;
	mutex_unlock(&windowdev->lock);
	if(release)free(windowdev);
}

static bool window_client_detach_locked(window_client*client,bool*released){
	window_device*windowdev;
	window_client**entry;
	uintn_t event_flags;
	if(!client||!released)return false;
	windowdev=client->device;
	if(client->closing)return false;
	client->closing=true;
	/* Stop direct users from enqueueing work while teardown drains it. */
	event_flags=spinlock_lock_irqsave(&client->event_lock);
	client->closed=true;
	spinlock_unlock_irqrestore(&client->event_lock,event_flags);
	if(windowdev->manager==client){
		windowdev->manager=NULL;
		windowdev->gesture_generation++;
		if(!windowdev->gesture_generation)windowdev->gesture_generation++;
		if(++windowdev->manager_epoch==0)windowdev->manager_epoch=1;
		*released=true;
	}else *released=false;
	client->manager=false;
	for(entry=&windowdev->clients;*entry&&*entry!=client;entry=&(*entry)->next);
	if(*entry)*entry=client->next;
	client->next=NULL;
	client->listed=false;
	client->has_window=false;
	return true;
}

static void window_client_finish_close(window_client*client,bool released,
	unsigned owned_users){
	window_device*windowdev=client->device;
	window_seat_gesture_owner revoke={0};
	uintn_t flags;
	int r=0;
	if(released){
		revoke=(window_seat_gesture_owner){
			.identity=NULL,.generation=windowdev->gesture_generation,
		};
		window_device_gesture_owner_changed(windowdev,&revoke);
	}
	if(released&&windowdev->display)display_scanout_release(windowdev->display,client);
	if(released)window_device_publish_event(windowdev,WINDOW_EVENT_MANAGER_CLAIM_RELEASED);
	window_client_owner_unlink(client);
	window_device_accessibility_release_owner(client);
	window_device_clipboard_release_owner(client);
	window_device_ime_revoke_client(client);
	window_input_release_touchpads(client);
	/* A request may be asleep in Gfx2D Wait(-1); wake it before draining users. */
	window_gfx2d_cancel(client);
	(void)cancel_work_sync(&client->event_work);
	/* Let competing close paths drop any references they own. */
	mutex_unlock(&windowdev->endpoint_lifetime_lock);
	/*
	 * The bus going takes the lifetime lock to close this client too, so it is
	 * waited for without it. From the bus going itself this does not wait.
	 */
	ipcbus_kwatch_cancel(client->watch);
	client->watch=NULL;
	while(__atomic_load_n(&client->users,__ATOMIC_ACQUIRE)>owned_users){
		if(sched_is_enabled())task_yield();
		else cpu_relax();
	}
	(void)mutex_lock_uninterruptible(&windowdev->endpoint_lifetime_lock);
	/* Requests hold a client reference while they use the accessibility tree. */
	window_device_accessibility_destroy(client,true);
	if((r=mutex_lock_uninterruptible(&client->control_lock))==0){
		window_gfx2d_close(client);
		r=window_client_destroy_surface(client,false);
		mutex_unlock(&client->control_lock);
	}
	if(r){
		flags=spinlock_lock_irqsave(&windowdev->clients_lock);
		client->next=windowdev->retired;
		windowdev->retired=client;
		spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
		window_device_manager_scene_changed(windowdev);
		window_device_schedule_retired_reap(windowdev);
		log_warn("deferred window close cleanup: %s",strerror(r));
		if(owned_users)window_client_put(client);
		mutex_unlock(&windowdev->endpoint_lifetime_lock);
		return;
	}
	if(owned_users)window_client_put(client);
	window_client_free(client);
	mutex_unlock(&windowdev->endpoint_lifetime_lock);
}

void window_client_close(window_client*client){
	window_device*windowdev;
	uintn_t flags;
	bool released;
	if(!client)return;
	windowdev=client->device;
	if(mutex_lock_uninterruptible(&windowdev->endpoint_lifetime_lock)!=0)return;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	if(!window_client_detach_locked(client,&released)){
		spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
		mutex_unlock(&windowdev->endpoint_lifetime_lock);
		return;
	}
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	window_client_finish_close(client,released,0);
}

void window_client_close_owned(window_client*client){
	window_device*windowdev;
	uintn_t flags;
	bool released;
	if(!client)return;
	windowdev=client->device;
	if(mutex_lock_uninterruptible(&windowdev->endpoint_lifetime_lock)!=0){
		window_client_put(client);
		return;
	}
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	if(!window_client_detach_locked(client,&released)){
		spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
		window_client_put(client);
		mutex_unlock(&windowdev->endpoint_lifetime_lock);
		return;
	}
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	window_client_finish_close(client,released,1);
}

void window_client_close_held(window_client*client){
	if(client&&__atomic_load_n(&client->users,__ATOMIC_ACQUIRE))
		window_client_close_owned(client);
	else
		window_client_close(client);
}

static void window_device_reap_retired(window_device*windowdev){
	window_client*client;
	uintn_t flags;
	int r;
	if(unlikely(!windowdev))return;
	for(;;){
		flags=spinlock_lock_irqsave(&windowdev->clients_lock);
		client=windowdev->retired;
		if(client)windowdev->retired=client->next,client->next=NULL;
		spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
		if(!client)return;
		r=mutex_lock_uninterruptible(&client->control_lock);
		if(!r){
			r=window_client_destroy_surface(client,false);
			mutex_unlock(&client->control_lock);
		}
		if(r){
			flags=spinlock_lock_irqsave(&windowdev->clients_lock);
			client->next=windowdev->retired;
			windowdev->retired=client;
			spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
			return;
		}
		window_client_free(client);
	}
}

static void window_device_retired_reap_work(work_struct*work){
	window_device*windowdev=container_of_work(work,window_device,retired_reap_work);
	window_device_retry_retired_reap(windowdev);
}

static void window_device_retry_retired_reap(window_device*windowdev){
	window_device_reap_retired(windowdev);
	if(window_device_retired_pending(windowdev))
		window_device_schedule_retired_reap(windowdev);
}

/* A detach probe must leave a transiently failed retired client armed. */
static void window_device_detach_reap(window_device*windowdev){
	if(!windowdev)return;
	(void)cancel_delayed_work_sync(&windowdev->retired_reap_work);
	window_device_retry_retired_reap(windowdev);
}

#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
void window_device_reap_retired_test(window_device*windowdev){
	/* The fixture is not attached through the display registry. */
	if(windowdev&&!windowdev->retired_reap_work.work.func)
		delayed_work_init(&windowdev->retired_reap_work,window_device_retired_reap_work);
	window_device_detach_reap(windowdev);
}
#endif
/* Output serials start at 1 and are never reused. */
static uint64_t window_device_next_serial;

static int window_device_attach(device*display){
	window_device*windowdev;
	display_device*display_device=display?display->data:NULL;
	display_record record={0};
	unsigned index=0;
	int r;
	if (unlikely(!display || (display->status != DEVICE_PROBING &&
				 display->status != DEVICE_STARTED)))
		return ENODEV;
	CHKRET(window_device_registry_reserve(&index));
	if(unlikely(!(windowdev=zalloc(sizeof(*windowdev))))){
		r=ENOMEM;
		goto fail_index;
	}
	if(!display_device||!display_device->endpoint||
		display_endpoint_record_get(display_device->endpoint,&record)!=0||
		!record.connected){
		r=ENODEV;
		free(windowdev);
		goto fail_index;
	}
	windowdev->display=display,windowdev->index=index;
	delayed_work_init(&windowdev->retired_reap_work,window_device_retired_reap_work);
	windowdev->eink_capable=of_read_bool(&display->of,"eink-display");
	windowdev->eink_refresh_hz=windowdev->eink_capable?1:60;
	windowdev->eink_update_ms=windowdev->eink_capable?120:1;
	windowdev->eink_partial_limit=windowdev->eink_capable?3:0;
	windowdev->eink_temperature_millidegrees=25000;
	windowdev->eink_generation=1;
	{
		uint32_t value;
		if(!of_read_u32(&display->of,"eink-refresh-hz",&value)&&value)windowdev->eink_refresh_hz=value;
		if(!of_read_u32(&display->of,"eink-update-ms",&value)&&value)windowdev->eink_update_ms=value;
		if(!of_read_u32(&display->of,"eink-partial-limit",&value))windowdev->eink_partial_limit=value;
		if(!of_read_u32(&display->of,"eink-temperature-millidegrees",&value))
			windowdev->eink_temperature_millidegrees=value>INT32_MAX?INT32_MAX:(int32_t)value;
	}
	windowdev->endpoint_id=record.id;
	windowdev->attachment_id=record.attachment;
	windowdev->endpoint_role=record.role;
	windowdev->endpoint_scanout=record.scanout;
	strlcpy(windowdev->connector_key,record.connector_key,sizeof(windowdev->connector_key));
	windowdev->serial=__atomic_add_fetch(&window_device_next_serial,1,__ATOMIC_RELAXED);
	windowdev->manager_generation=1;
	windowdev->gesture_generation=1;
	windowdev->manager_epoch=1;
	windowdev->accessibility_generation=1;
	mutex_init(&windowdev->lock,"window-device");
	mutex_init(&windowdev->endpoint_lifetime_lock,"window-endpoint-lifetime");
	mutex_init(&windowdev->eink_lock,"window-eink");
	window_device_clipboard_init(windowdev);
	spinlock_init(&windowdev->clients_lock);
	snprintf(windowdev->path,sizeof(windowdev->path),WINDOW_BUS_PREFIX "%u",index);
	if((r=window_compositor_create(display,&windowdev->compositor))!=0)goto fail_device;
	if((r=window_seat_create(
		windowdev->compositor,window_device_seat_event,windowdev,&windowdev->seat
	))!=0)goto fail_compositor;
	windowdev->seat->seat_id=index;
	r = window_input_add_output(windowdev);
	if (r)
		goto fail_input;
	r = window_bus_register(windowdev);
	if (r)
		goto fail_input;
	r = window_eink_register(windowdev);
	if (r)
		goto fail_bus;
	r = window_device_registry_publish(windowdev);
	if (r)
		goto fail_eink;
	window_input_retarget_outputs();
	window_bus_outputs_changed();
	dev_info(display,"serving windows at %s",windowdev->path);
	return 0;

	fail_eink:
	window_eink_unregister(windowdev);
	fail_bus:
	window_bus_unregister(windowdev);
fail_input:
	window_input_remove_output(windowdev);
	while(__atomic_load_n(&windowdev->input_users,__ATOMIC_ACQUIRE)){
		if(sched_is_enabled())task_yield();
		else cpu_relax();
	}
	fail_seat:
	(void)window_seat_destroy(windowdev->seat);
	fail_compositor:
	(void)window_compositor_destroy(windowdev->compositor);
	fail_device:
	free(windowdev);
	fail_index:
	window_device_registry_release(index);
	return r;
}

static int window_device_detach(device*display){
	window_device*windowdev=window_device_find(display);
	window_compositor*compositor;
	window_seat*seat;
	int r;
	if(unlikely(!windowdev))RET(ENODEV);
	window_device_detach_reap(windowdev);
	CHKRET(mutex_lock(&windowdev->lock));
	if(unlikely(windowdev->teardown_complete||(!windowdev->registered&&!windowdev->unregistering))){
		mutex_unlock(&windowdev->lock);
		RET(ENODEV);
	}
	if (windowdev->registered && windowdev->client_count) {
		mutex_unlock(&windowdev->lock);
		window_device_revoke(windowdev);
		window_device_reap_retired(windowdev);
		CHKRET(mutex_lock(&windowdev->lock));
	}
	if(unlikely(windowdev->client_count)){
		/* A failed retired cleanup must remain armed after a detach probe. */
		if(window_device_retired_pending(windowdev))
			window_device_schedule_retired_reap(windowdev);
		mutex_unlock(&windowdev->lock);
		RET(EBUSY);
	}
	if(windowdev->registered){
		window_device_registry_disable(windowdev);
		window_input_remove_output(windowdev);
		window_bus_outputs_changed();
	}
	compositor=windowdev->compositor;
	seat=windowdev->seat;
	mutex_unlock(&windowdev->lock);
	/* Property destruction drains readers before this lifetime lock is taken. */
	window_bus_unregister(windowdev);
	if((r=mutex_lock(&windowdev->endpoint_lifetime_lock))!=0)return r;
	window_eink_unregister(windowdev);
	while(__atomic_load_n(&windowdev->input_users,__ATOMIC_ACQUIRE)){
		if(sched_is_enabled())task_yield();
		else cpu_relax();
	}
	if(seat){
		r=window_seat_shutdown(seat);
		if(r&&r!=ENODEV&&r!=EOVERFLOW){
			mutex_unlock(&windowdev->endpoint_lifetime_lock);
			return r;
		}
		r=window_seat_destroy(seat);
		if(r&&r!=ENODEV){
			mutex_unlock(&windowdev->endpoint_lifetime_lock);
			return r;
		}
		(void)mutex_lock_uninterruptible(&windowdev->lock);
		if(windowdev->seat==seat)windowdev->seat=NULL;
		mutex_unlock(&windowdev->lock);
	}
	window_device_clipboard_destroy(windowdev);
	r=window_compositor_destroy(compositor);
	if(r&&r!=ENODEV){
		mutex_unlock(&windowdev->endpoint_lifetime_lock);
		return r;
	}
	window_device_registry_remove(windowdev);
	(void)mutex_lock_uninterruptible(&windowdev->lock);
	windowdev->compositor=NULL;
	windowdev->display=NULL;
	windowdev->teardown_complete=true;
	mutex_unlock(&windowdev->lock);
	mutex_unlock(&windowdev->endpoint_lifetime_lock);
	free(windowdev);
	return 0;
}

static void window_device_display_commit_done(
	device*display,uint64_t cookie,uint64_t generation,int status
){
	window_device*windowdev=window_device_acquire_display(display);
	if(!windowdev)return;
	{
		struct window_event done={.type=WINDOW_EVENT_COMMIT_DONE};
		if(window_eink_commit_done(windowdev,&done,cookie,generation,status))
			window_device_publish_event_data(windowdev,&done);
	}
	window_device_release_output(windowdev);
}

static void window_device_display_notify(device*display,uint32_t event){
	window_device*windowdev=(event&DISPLAY_NOTIFY_ENDPOINT_REVOKED)?
		window_device_acquire_display_any(display):window_device_acquire_display(display);
	if(!windowdev)return;
	if(event&DISPLAY_NOTIFY_ENDPOINT_REVOKED)
		window_device_revoke(windowdev);
	if(event&DISPLAY_NOTIFY_COMMIT_DONE)
		window_device_publish_event(windowdev,WINDOW_EVENT_COMMIT_DONE);
	if(event&DISPLAY_NOTIFY_FIRMWARE_RETIRED)
		window_device_publish_event(windowdev,WINDOW_EVENT_FIRMWARE_RETIRED);
	if(event&DISPLAY_NOTIFY_MODE_CHANGED)
		window_bus_outputs_changed();
	if(event&DISPLAY_NOTIFY_FIRST_FRAME)
		window_device_manager_first_frame(windowdev);
	window_device_release_output(windowdev);
	/* A new logical size lists the outputs again, so sessions lay them out anew. */
	if(event&DISPLAY_NOTIFY_GEOMETRY_CHANGED)window_bus_outputs_changed();
}

void window_device_revoke(window_device*windowdev){
	uintn_t flags;
	if(!windowdev)return;
	(void)mutex_lock_uninterruptible(&windowdev->lock);
	if(!windowdev->registered||windowdev->unregistering){
		mutex_unlock(&windowdev->lock);
		return;
	}
	window_device_registry_disable(windowdev);
	window_input_remove_output(windowdev);
	mutex_unlock(&windowdev->lock);
	/* Revoke is irreversible: no old client may retain Present or input. */
	for (;;) {
		window_client *client;

		/* Keep one reference across the unlock and irreversible close. */
		flags = spinlock_lock_irqsave(&windowdev->clients_lock);
		client = windowdev->clients;
		if (client && window_client_get_locked(client)) {
			spinlock_unlock_irqrestore(&windowdev->clients_lock, flags);
			window_client_close_owned(client);
			continue;
		}
		spinlock_unlock_irqrestore(&windowdev->clients_lock, flags);
		break;
	}
	window_device_reap_retired(windowdev);
	window_bus_outputs_changed();
}

static display_client window_display_client={
	.added=window_device_attach,
	.removed=window_device_detach,
	.notify=window_device_display_notify,
	.commit_done=window_device_display_commit_done,
};

static void window_device_init(void){
	int r;
	if((r=window_bus_init())!=0)log_warn("window outputs listing: %s",strerror(r));
	r=display_client_register(&window_display_client);
	if(r&&r!=EALREADY)log_warn("register display client failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(window_device_init);
