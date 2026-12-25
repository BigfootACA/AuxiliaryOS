/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Ordered input-core routing across horizontally arranged window outputs.
 */

#define TAG "window-input"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/of.h>
#include<kernel/core/of-tree.h>
#include<kernel/interaction/input/input-stream.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/memory.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/input/input.h>
#include<kernel/task/task.h>
#include<kernel/task/handoff.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/video/screen.h>
#include<kernel/video/seat.h>
#include<sys/window.h>
#include"device-private.h"
#include"seat-private.h"

#define WINDOW_INPUT_INITIAL_SOURCES 32U
#define WINDOW_INPUT_FRAME_EVENTS 32U
#define WINDOW_INPUT_FRAME_QUEUE 64U
#define WINDOW_INPUT_OUTPUT_NONE UINT_MAX
#define WINDOW_INPUT_GRAB_EDGES 8U
#define WINDOW_INPUT_BUS_ROOT "/kernel/window"

typedef struct window_input_source window_input_source;
typedef struct window_input_frame window_input_frame;

/* An output by identity: a reused index has a new serial (docs/design/panel-input-binding.md 3.2). */
typedef struct window_input_output{
	unsigned index;
	uint64_t serial;
}window_input_output;

#define WINDOW_INPUT_IDENTITY_NONE ((window_input_output){WINDOW_INPUT_OUTPUT_NONE,0})

typedef struct window_input_grab_edge{
	uint64_t seq;
	bool grabbed;
}window_input_grab_edge;

struct window_input_source{
	input_dev*device;
	input_event_data pending[WINDOW_INPUT_FRAME_EVENTS];
	unsigned pending_count;
	unsigned output_index;
	unsigned preferred_index;
	unsigned role_deferred_output;
	unsigned current_slot;
	uint32_t active_slots;
	bool pending_overflow;
	bool lost;
	bool direct;
	bool pointer;
	bool relative;
	bool keyboard;
	bool dial;
	bool explicit_binding;
	bool touchpad_grabbed;
	/* The window client which holds the grab, given back when it goes. */
	const void*touchpad_owner;
	bool blocked;
	bool repeat_sync_pending;
	bool used;
	/*
	 * Direct sources only. The binding (dt_kind, client) decides target; the
	 * routing (current, delivered_slots) is where frames go now. Only the
	 * worker delivers and applies resets; a reset is an epoch increment.
	 */
	uint8_t dt_kind;
	bool client_bound;
	bool panel_warned;
	bool report_open;
	bool grab_blocked;
	bool grabbed_shown;
	window_input_output client;
	window_input_output target;
	window_input_output current;
	uint32_t delivered_slots;
	unsigned delivery_slot;
	uint64_t epoch;
	uint64_t handled_epoch;
	uint64_t grab_seq_handled;
	window_input_grab_edge edges[WINDOW_INPUT_GRAB_EDGES];
	unsigned edge_head;
	unsigned edge_count;
	uint64_t dropped_grab_edges;
	/* What was last logged, so each change is logged once. */
	uint8_t logged_kind;
	window_input_output logged_target;
	window_input_output logged_current;
	bool logged;
};

struct window_input_frame{
	input_dev*device;
	input_event_data events[WINDOW_INPUT_FRAME_EVENTS];
	unsigned count;
	/* Direct frames: the source epoch at enqueue and the grab_seq at dispatch. */
	uint64_t epoch;
	uint64_t grab_seq;
	bool direct;
	bool relative;
	bool suppress;
	bool dropped;
};

static spinlock window_input_lock=spinlock_initiator;
static mutex window_input_dispatch_lock=mutex_initiator("window-input-dispatch");
static wait_queue window_input_wait=wait_queue_initiator("window-input");
static task*window_input_task;
static window_input_source*window_input_sources;
static size_t window_input_source_capacity;
static size_t window_input_source_count;
static window_input_frame window_input_frames[WINDOW_INPUT_FRAME_QUEUE];
static unsigned window_input_frame_head;
static unsigned window_input_frame_count;
static unsigned window_input_pointer_output=WINDOW_INPUT_OUTPUT_NONE;
static unsigned window_input_focus_output=WINDOW_INPUT_OUTPUT_NONE;
static uint64_t window_input_generation;
static bool window_input_draining;
#ifdef CONFIG_FULL_SELFTEST
static void(*window_input_test_before_route)(input_dev*device);

void window_input_test_set_before_route_hook(
	void(*hook)(input_dev*device)
){
	window_input_test_before_route=hook;
}
#endif
/* A direct source has a reset or a grab edge for the worker. */
static bool window_input_reset_pending;
static bool window_input_worker_busy;
static bool window_input_test_held;
static window_input_delivery_hook window_input_test_delivery;
static ipcbus_kproperty*window_input_bindings_property;
static uint64_t window_input_publishes;
static window_input_observer window_input_test_observer;

static bool window_input_match(input_dev*source,void*data){
	(void)data;
	if(unlikely(!source))return false;
	if(source->kind!=INPUT_DEVICE_GENERIC)return true;
	return (source->properties&(INPUT_PROP_POINTER|INPUT_PROP_DIRECT))||
		(input_get_ime_roles(source)&INPUT_IME_ROLE_BIT(INPUT_IME_ROLE_CONTROLLER))||
		input_test_capability(source,EV_KEY,KEY_ENTER)||
		input_test_capability(source,EV_KEY,BTN_LEFT)||
		input_test_capability(source,EV_REL,REL_X)||
		input_test_capability(source,EV_REL,REL_DIAL)||
		input_test_capability(source,EV_ABS,ABS_RUDDER)||
		input_test_capability(source,EV_ABS,ABS_X)||
		input_test_capability(source,EV_ABS,ABS_MT_POSITION_X);
}

static bool window_input_is_pointer(input_dev*device,bool direct){
	/* A gamepad's sticks are absolute axes, but they never drive a pointer. */
	if(direct||device->kind==INPUT_DEVICE_GAMEPAD)return false;
	return device->kind==INPUT_DEVICE_MOUSE||device->kind==INPUT_DEVICE_TOUCHPAD||
		device->kind==INPUT_DEVICE_TABLET||(device->properties&INPUT_PROP_POINTER)||
		input_test_capability(device,EV_REL,REL_X)||input_test_capability(device,EV_REL,REL_Y)||
		input_test_capability(device,EV_ABS,ABS_X)||input_test_capability(device,EV_ABS,ABS_Y);
}

static bool window_input_is_keyboard(input_dev*device,bool direct,bool pointer){
	if(direct||pointer)return false;
	return device->kind==INPUT_DEVICE_KEYBOARD||device->kind==INPUT_DEVICE_BUTTONS||
		device->kind==INPUT_DEVICE_REMOTE_CONTROL||device->kind==INPUT_DEVICE_GAMEPAD||
		device->kind==INPUT_DEVICE_GENERIC;
}

#ifdef CONFIG_FULL_SELFTEST
/* Selftest only: how the window layer would take this device, without registering it. */
int window_input_test_classify(input_dev*device,bool*pointer,bool*keyboard){
	if(!device||!pointer||!keyboard)return EINVAL;
	bool direct=(device->properties&INPUT_PROP_DIRECT)||device->kind==INPUT_DEVICE_TOUCHSCREEN;
	*pointer=window_input_is_pointer(device,direct);
	*keyboard=window_input_is_keyboard(device,direct,*pointer);
	return 0;
}
#endif

static void window_input_source_init(window_input_source*source,input_dev*device){
	memzero(source,sizeof(*source));
	source->device=device;
	source->output_index=WINDOW_INPUT_OUTPUT_NONE;
	source->preferred_index=WINDOW_INPUT_OUTPUT_NONE;
	source->role_deferred_output=WINDOW_INPUT_OUTPUT_NONE;
	source->direct=(device->properties&INPUT_PROP_DIRECT)||device->kind==INPUT_DEVICE_TOUCHSCREEN;
	source->pointer=window_input_is_pointer(device,source->direct);
	source->relative=source->pointer&&
		(input_test_capability(device,EV_REL,REL_X)||input_test_capability(device,EV_REL,REL_Y));
	source->keyboard=window_input_is_keyboard(device,source->direct,source->pointer);
	source->dial=input_test_capability(device,EV_REL,REL_DIAL)||
		input_test_capability(device,EV_ABS,ABS_RUDDER);
	source->client=source->target=source->current=WINDOW_INPUT_IDENTITY_NONE;
	if(source->direct){
		/* The DT says where the device lies: on a panel, on an unresolvable one, or nowhere. */
		if(device->panel_fdt)source->dt_kind=WINDOW_INPUT_BIND_PANEL;
		else if(device->dev&&of_get_property(&device->dev->of,"panel",NULL))source->dt_kind=WINDOW_INPUT_BIND_INVALID;
		else source->dt_kind=WINDOW_INPUT_BIND_NONE;
	}
	source->used=true;
	window_input_source_count++;
	window_input_generation++;
}

static window_input_source*window_input_find_source_locked(input_dev*device){
	for(size_t index=0;index<window_input_source_capacity;index++){
		window_input_source*source=&window_input_sources[index];
		if(source->used&&source->device==device)return source;
	}
	return NULL;
}

static window_input_source*window_input_create_source_locked(input_dev*device){
	window_input_source*available=NULL;
	for(size_t index=0;index<window_input_source_capacity;index++){
		window_input_source*source=&window_input_sources[index];
		if(!source->used&&!available)available=source;
	}
	if(!available)return NULL;
	window_input_source_init(available,device);
	return available;
}

bool window_input_device_targets_output(
	input_dev*device,unsigned output_index,unsigned default_index
){
	window_input_source*source;
	uintn_t flags;
	bool target=false;
	if(!device||output_index==WINDOW_INPUT_OUTPUT_NONE)return false;
	flags=spinlock_lock_irqsave(&window_input_lock);
	if((source=window_input_find_source_locked(device))){
		unsigned index=source->preferred_index;
		/* A direct source is bound by identity: its panel or a client names the output. */
		if(source->direct)index=source->target.index;
		else if(index==WINDOW_INPUT_OUTPUT_NONE&&!source->explicit_binding)
			index=default_index;
		target=index==output_index;
	}else target=output_index==default_index;
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	return target;
}

static int window_input_add_source(input_dev*device){
	window_input_source*replacement=NULL,*retired=NULL;
	size_t replacement_capacity=0;
	uintn_t flags;
	int r;
	if(unlikely(!device))RET(EINVAL);
	for(;;){
		flags=spinlock_lock_irqsave(&window_input_lock);
		if(window_input_find_source_locked(device))r=0;
		else if(window_input_source_count<window_input_source_capacity)
			r=window_input_create_source_locked(device)?0:EFAULT;
		else if(replacement&&replacement_capacity>window_input_source_capacity){
			if(window_input_source_capacity)memcpy(
				replacement,window_input_sources,
				window_input_source_capacity*sizeof(*replacement)
			);
			retired=window_input_sources;
			window_input_sources=replacement;
			window_input_source_capacity=replacement_capacity;
			replacement=NULL;
			r=window_input_create_source_locked(device)?0:EFAULT;
		}else r=EAGAIN;
		spinlock_unlock_irqrestore(&window_input_lock,flags);
		kvfree(retired);
		retired=NULL;
		if(r!=EAGAIN){
			kvfree(replacement);
			return r;
		}
		kvfree(replacement);
		replacement=NULL;
		flags=spinlock_lock_irqsave(&window_input_lock);
		replacement_capacity=window_input_source_capacity;
		spinlock_unlock_irqrestore(&window_input_lock,flags);
		if(!replacement_capacity)replacement_capacity=WINDOW_INPUT_INITIAL_SOURCES;
		else{
			if(replacement_capacity>SIZE_MAX/2U)RET(EOVERFLOW);
			replacement_capacity*=2U;
		}
		if(replacement_capacity>SIZE_MAX/sizeof(*replacement))RET(EOVERFLOW);
		if(unlikely(!(replacement=kvzalloc(replacement_capacity*sizeof(*replacement)))))RET(ENOMEM);
	}
}

static void window_input_remove_source(input_dev*device){
	window_input_source*source;
	uintn_t flags=spinlock_lock_irqsave(&window_input_lock);
	if((source=window_input_find_source_locked(device))){
		if(source->relative&&source->output_index==window_input_pointer_output)
			window_input_pointer_output=WINDOW_INPUT_OUTPUT_NONE;
		memzero(source,sizeof(*source));
		if(window_input_source_count)window_input_source_count--;
		window_input_generation++;
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
}

static bool window_input_same_output(window_input_output a,window_input_output b){
	return a.index==b.index&&(a.index==WINDOW_INPUT_OUTPUT_NONE||a.serial==b.serial);
}

static bool window_input_has_output(window_input_output output){
	return output.index!=WINDOW_INPUT_OUTPUT_NONE;
}

static window_input_output window_input_output_of(window_device*windowdev){
	return windowdev?(window_input_output){windowdev->index,windowdev->serial}:WINDOW_INPUT_IDENTITY_NONE;
}

/* The output by identity, acquired; NULL when gone or replaced. */
static window_device*window_input_acquire_identity(window_input_output output){
	window_device*windowdev;
	if(!window_input_has_output(output))return NULL;
	if(!(windowdev=window_device_acquire_output(output.index)))return NULL;
	if(windowdev->serial==output.serial)return windowdev;
	window_device_release_output(windowdev);
	return NULL;
}

/* A device on a panel, such as its touchscreen, belongs to the output showing that panel. */
static bool window_input_on_output(input_dev*device,window_device*target){
	of_node panel;
	return device&&device->panel_fdt&&target&&target->display&&
		display_get_panel(target->display,&panel)==0&&
		(const void*)of_node_get_fdt(&panel)==device->panel_fdt&&panel.node==device->panel_node;
}

static uint8_t window_input_kind_locked(const window_input_source*source){
	return source->client_bound?WINDOW_INPUT_BIND_CLIENT:source->dt_kind;
}

/*
 * The target a direct source should go to (section 3.1), skipping the output
 * at excluded while it is being removed. A client binding whose output is gone
 * ends here, and the source follows its DT again.
 */
static window_input_output window_input_compute_target_locked(window_input_source*source,unsigned excluded){
	window_input_output found=WINDOW_INPUT_IDENTITY_NONE;
	window_device*windowdev;
	size_t cursor=0;
	if(source->client_bound){
		if(source->client.index!=excluded&&(windowdev=window_input_acquire_identity(source->client))){
			window_device_release_output(windowdev);
			return source->client;
		}
		source->client_bound=false;
		source->client=WINDOW_INPUT_IDENTITY_NONE;
	}
	switch(source->dt_kind){
	case WINDOW_INPUT_BIND_NONE:
		while((windowdev=window_device_acquire_next_output(&cursor))){
			bool usable=windowdev->index!=excluded;
			if(usable)found=window_input_output_of(windowdev);
			window_device_release_output(windowdev);
			if(usable)break;
		}
		break;
	case WINDOW_INPUT_BIND_PANEL:
		while((windowdev=window_device_acquire_next_output(&cursor))){
			bool match=windowdev->index!=excluded&&window_input_on_output(source->device,windowdev);
			if(match)found=window_input_output_of(windowdev);
			window_device_release_output(windowdev);
			if(match)break;
		}
		break;
	default:break;
	}
	return found;
}

/* A new target; current follows at once when no contact is down on it (section 3.2). */
static bool window_input_retarget_locked(window_input_source*source,unsigned excluded){
	window_input_output target=window_input_compute_target_locked(source,excluded);
	bool changed=!window_input_same_output(target,source->target);
	source->target=target;
	if(!source->delivered_slots&&!source->report_open&&!window_input_same_output(source->current,target)){
		source->current=target;
		changed=true;
	}
	return changed;
}

static bool window_input_retarget_all_locked(unsigned excluded){
	bool changed=false;
	for(size_t index=0;index<window_input_source_capacity;index++){
		window_input_source*source=&window_input_sources[index];
		if(source->used&&source->direct&&window_input_retarget_locked(source,excluded))changed=true;
	}
	return changed;
}

/* A reset of a direct source: an epoch increment the worker applies (section 3.2). */
static void window_input_reset_locked(window_input_source*source){
	source->epoch++;
	window_input_reset_pending=true;
}

static void window_input_update_contacts_locked(
	window_input_source*source,const input_event_data*event
){
	if(!source->direct)return;
	if(event->type==EV_SYN&&event->code==SYN_DROPPED){
		source->active_slots=0;
	}else if(event->type==EV_ABS&&event->code==ABS_MT_SLOT){
		if(event->value>=0&&event->value<32)source->current_slot=(unsigned)event->value;
	}else if(event->type==EV_ABS&&event->code==ABS_MT_TRACKING_ID){
		uint32_t bit=(uint32_t)BIT(source->current_slot);
		if(event->value>=0)source->active_slots|=bit;
		else source->active_slots&=~bit;
	}else if(event->type==EV_KEY&&event->code==BTN_TOUCH&&(event->value==0||event->value==1)){
		if(event->value)source->active_slots|=1U;
		else source->active_slots&=~1U;
	}
}

static bool window_input_enqueue_locked(
	window_input_source*source,const input_event_data*events,unsigned count,
	bool relative,bool suppress,bool dropped,bool*drain
){
	window_input_frame*frame;
	unsigned index;
	if(unlikely(!source||!count||count>WINDOW_INPUT_FRAME_EVENTS))return false;
	if(unlikely(window_input_frame_count>=ARRAY_SIZE(window_input_frames)))return false;
	if(input_device_get(source->device)!=0)return false;
	index=(window_input_frame_head+window_input_frame_count)%ARRAY_SIZE(window_input_frames);
	frame=&window_input_frames[index];
	memzero(frame,sizeof(*frame));
	frame->device=source->device;
	frame->count=count;
	frame->relative=relative;
	frame->suppress=suppress;
	frame->dropped=dropped;
	memcpy(frame->events,events,count*sizeof(events[0]));
	window_input_frame_count++;
	if(!window_input_draining){
		window_input_draining=true;
		if(drain)*drain=true;
	}
	return true;
}

static bool window_input_submit_report_locked(
	window_input_source*source,const input_event_data*event
){
	bool drain=false;
	if(event->type==EV_SYN&&event->code==SYN_DROPPED){
		source->pending_count=0;
		source->pending_overflow=false;
		if(window_input_enqueue_locked(source,event,1,source->relative,false,true,&drain))
			source->lost=false;
		else source->lost=true;
		return drain;
	}
	if(source->pending_count<ARRAY_SIZE(source->pending))
		source->pending[source->pending_count++]=*event;
	else source->pending_overflow=true;
	if(event->type!=EV_SYN||event->code!=SYN_REPORT)return false;
	if(source->pending_count){
		bool dropped=source->pending_overflow||source->lost;
		if(window_input_enqueue_locked(
			source,source->pending,source->pending_count,source->relative,false,dropped,&drain
		))source->lost=false;
		else source->lost=true;
	}
	source->pending_count=0;
	source->pending_overflow=false;
	return drain;
}

static bool window_input_submit_event_locked(
	window_input_source*source,const input_event_data*event
){
	bool suppress=source->blocked;
	bool drain=false;
	uint32_t active_before=source->active_slots;
	window_input_update_contacts_locked(source,event);
	if(source->blocked&&!active_before){
		source->blocked=false;
		source->output_index=WINDOW_INPUT_OUTPUT_NONE;
		suppress=false;
		window_input_generation++;
	}
	/* Soft repeats are regenerated by the input core. Drop their key and
	 * SYN_REPORT together before they occupy the physical-input reserve. */
	if(source->repeat_sync_pending){
		source->repeat_sync_pending=false;
		if(event->type==EV_SYN&&event->code==SYN_REPORT)return false;
	}
	if(event->type==EV_KEY&&event->value==2&&
		window_input_frame_count>=WINDOW_INPUT_FRAME_QUEUE/2U){
		source->repeat_sync_pending=true;
		return false;
	}
	if(window_input_enqueue_locked(source,event,1,false,suppress,source->lost,&drain))
		source->lost=false;
	else source->lost=true;
	return drain;
}

static int window_input_reassign_roles(input_dev*device,window_device*target){
	size_t other_cursor=0;
	window_device*other;
	if(unlikely(!device||!target))return EINVAL;
	while((other=window_device_acquire_next_output(&other_cursor))){
		if(other!=target)(void)window_seat_unassign_input(other->seat,device);
		window_device_release_output(other);
	}
	return window_seat_assign_input(target->seat,device);
}

/* A direct event becomes a frame stamped with its epoch and grab sequence. */
/*
 * A lost event (SYN_DROPPED, a full queue) is a reset instead, and a reset
 * always wakes the worker.
 */
static bool window_input_submit_direct_locked(
	window_input_source*source,const input_event_data*event,uint64_t grab_seq
){
	bool drain=false;
	if(event->type==EV_SYN&&event->code==SYN_DROPPED){
		window_input_reset_locked(source);
		return true;
	}
	if(!window_input_enqueue_locked(source,event,1,false,false,false,&drain)){
		window_input_reset_locked(source);
		return true;
	}
	unsigned index=(window_input_frame_head+window_input_frame_count-1U)%ARRAY_SIZE(window_input_frames);
	window_input_frames[index].direct=true;
	window_input_frames[index].epoch=source->epoch;
	window_input_frames[index].grab_seq=grab_seq;
	return drain;
}

static window_device*window_input_acquire_target(
	input_dev*device,bool relative,bool pointer_motion
){
	window_device*target,*confirmed;
	for(unsigned attempt=0;attempt<3;attempt++){
		window_input_source*source;
		unsigned index,preferred;
		unsigned role_deferred_output;
		uint64_t generation;
		bool keyboard,blocked,grabbed,retry_roles;
		int role_error=0;
		uintn_t flags=spinlock_lock_irqsave(&window_input_lock);
		source=window_input_find_source_locked(device);
		if(!source){
			spinlock_unlock_irqrestore(&window_input_lock,flags);
			return NULL;
		}
		if(device->detached){
			spinlock_unlock_irqrestore(&window_input_lock,flags);
			return NULL;
		}
		blocked=source->blocked;
		grabbed=source->touchpad_grabbed;
		keyboard=source->keyboard;
		preferred=source->preferred_index;
		role_deferred_output=source->role_deferred_output;
		if(!pointer_motion&&(keyboard||source->dial))index=window_input_focus_output;
		else if(relative&&window_input_pointer_output!=WINDOW_INPUT_OUTPUT_NONE)
			index=window_input_pointer_output;
		else index=source->output_index;
		generation=window_input_generation;
		spinlock_unlock_irqrestore(&window_input_lock,flags);
		if(blocked||grabbed)return NULL;
		target=index!=WINDOW_INPUT_OUTPUT_NONE?window_device_acquire_output(index):NULL;
		if(!target&&preferred!=WINDOW_INPUT_OUTPUT_NONE)
			target=window_device_acquire_output(preferred);
		if(!target)target=window_device_acquire_first_output();
		if(!target)return NULL;
		flags=spinlock_lock_irqsave(&window_input_lock);
		source=window_input_find_source_locked(device);
		confirmed=window_device_acquire_output(target->index);
		if(
			source&&!source->blocked&&generation==window_input_generation&&
			confirmed==target
		){
			if(relative&&pointer_motion)window_input_pointer_output=target->index;
			if(!keyboard&&pointer_motion)source->output_index=target->index;
			retry_roles=role_deferred_output!=target->index;
			window_device_release_output(confirmed);
			confirmed=NULL;
			spinlock_unlock_irqrestore(&window_input_lock,flags);
			if(retry_roles)
				role_error=window_input_reassign_roles(device,target);
			flags=spinlock_lock_irqsave(&window_input_lock);
			source=window_input_find_source_locked(device);
			confirmed=window_device_acquire_output(target->index);
			if(source&&!source->blocked&&generation==window_input_generation&&
				confirmed==target){
				if(retry_roles)source->role_deferred_output=
					role_error==ENOSPC?target->index:WINDOW_INPUT_OUTPUT_NONE;
				spinlock_unlock_irqrestore(&window_input_lock,flags);
				if(confirmed)window_device_release_output(confirmed);
				return target;
			}
			spinlock_unlock_irqrestore(&window_input_lock,flags);
			(void)window_seat_unassign_input(target->seat,device);
			if(confirmed)window_device_release_output(confirmed);
			window_device_release_output(target);
			continue;
		}
		spinlock_unlock_irqrestore(&window_input_lock,flags);
		if(confirmed)window_device_release_output(confirmed);
		window_device_release_output(target);
	}
	return NULL;
}

static bool window_input_touchpad_grabbed(input_dev*device){
	window_input_source*source;
	uintn_t flags;
	bool grabbed=false;
	if(!device)return false;
	flags=spinlock_lock_irqsave(&window_input_lock);
	source=window_input_find_source_locked(device);
	if(source)grabbed=source->touchpad_grabbed;
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	return grabbed;
}

static int64_t window_input_add_saturated(int64_t value,int64_t increment){
	if(increment>0&&value>INT64_MAX-increment)return INT64_MAX;
	if(increment<0&&value<INT64_MIN-increment)return INT64_MIN;
	return value+increment;
}

static int window_input_output_info(window_device*windowdev,screen_info*info){
	if(unlikely(!windowdev||!windowdev->display||!info))RET(ENODEV);
	return window_output_logical_info(windowdev->display,info);
}

static void window_input_update_pointer_output(input_dev*device,window_device*target){
	window_input_source*source;
	window_device*confirmed;
	uintn_t flags=spinlock_lock_irqsave(&window_input_lock);
	source=window_input_find_source_locked(device);
	confirmed=target?window_device_acquire_output(target->index):NULL;
	if(source&&!source->blocked&&confirmed==target){
		source->output_index=target->index;
		window_input_pointer_output=target->index;
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	if(confirmed)window_device_release_output(confirmed);
}

static int window_input_resolve_pointer_output(
	window_device**target_result,input_dev*device,
	const input_event_data*motion,int64_t*x,int64_t*y,bool*crossed
){
	window_device*target,*next;
	screen_info output,next_output;
	bool changed=false;
	if(unlikely(!target_result||!(target=*target_result)||!device||!x||!y))RET(EINVAL);
	CHKRET(window_input_output_info(target,&output));
	for(;;){
		if(*x<0){
			next=window_device_acquire_adjacent_output(target->index,false);
			if(!next||window_input_output_info(next,&next_output)!=0){
				if(next)window_device_release_output(next);
				*x=0;
				break;
			}
			(void)window_seat_unassign_input(target->seat,device);
			(void)window_seat_depart_pointer(target->seat,device,motion);
			window_device_release_output(target);
			target=next,output=next_output;
			*x=window_input_add_saturated(*x,(int64_t)output.width);
			changed=true;
			continue;
		}
		if(*x>=(int64_t)output.width){
			int64_t overshoot=*x-(int64_t)output.width;
			next=window_device_acquire_adjacent_output(target->index,true);
			if(!next||window_input_output_info(next,&next_output)!=0){
				if(next)window_device_release_output(next);
				*x=(int64_t)output.width-1;
				break;
			}
			(void)window_seat_unassign_input(target->seat,device);
			(void)window_seat_depart_pointer(target->seat,device,motion);
			window_device_release_output(target);
			target=next,output=next_output,*x=overshoot;
			changed=true;
			continue;
		}
		break;
	}
	*y=MIN(MAX(*y,0),(int64_t)output.height-1);
	window_input_update_pointer_output(device,target);
	(void)window_seat_assign_input(target->seat,device);
	*target_result=target;
	if(crossed)*crossed=changed;
	return 0;
}

static void window_input_route_dropped(window_device*target,input_dev*device,const input_event_data*source){
	input_event_data dropped=*source;
	dropped.type=EV_SYN;
	dropped.code=SYN_DROPPED;
	dropped.value=0;
	(void)window_seat_route_input(target->seat,device,&dropped);
}

static void window_input_process_relative(window_input_frame*frame){
	window_device*pointer_target,*dial_target=NULL;
	window_seat_state state;
	input_event_data motion={0};
	int64_t dx=0,dy=0,x,y;
	bool moved=false,has_pointer=false,has_dial=false;
	for(unsigned index=0;index<frame->count;index++){
		input_event_data*event=&frame->events[index];
		if((event->type==EV_REL&&event->code==REL_DIAL)||
			(event->type==EV_ABS&&event->code==ABS_RUDDER))has_dial=true;
		else if(event->type!=EV_SYN)has_pointer=true;
	}
	pointer_target=has_pointer?
		window_input_acquire_target(frame->device,true,true):NULL;
	if(has_dial)dial_target=window_input_acquire_target(frame->device,false,false);
	if(unlikely(!pointer_target&&!dial_target))return;
#ifdef CONFIG_FULL_SELFTEST
	if(window_input_test_before_route)window_input_test_before_route(frame->device);
#endif
	if(unlikely(mutex_lock(&window_input_dispatch_lock)!=0)){
		if(dial_target)window_device_release_output(dial_target);
		if(pointer_target)window_device_release_output(pointer_target);
		return;
	}
	if(frame->suppress||window_input_touchpad_grabbed(frame->device)){
		frame->suppress=true;
		mutex_unlock(&window_input_dispatch_lock);
		if(dial_target)window_device_release_output(dial_target);
		if(pointer_target)window_device_release_output(pointer_target);
		return;
	}
	if(frame->dropped){
		if(pointer_target)window_input_route_dropped(
			pointer_target,frame->device,&frame->events[frame->count-1U]
		);
		if(dial_target&&dial_target!=pointer_target)window_input_route_dropped(
			dial_target,frame->device,&frame->events[frame->count-1U]
		);
		mutex_unlock(&window_input_dispatch_lock);
		if(dial_target)window_device_release_output(dial_target);
		if(pointer_target)window_device_release_output(pointer_target);
		return;
	}
	for(unsigned index=0;index<frame->count;index++){
		input_event_data*event=&frame->events[index];
		if(event->type!=EV_REL||(event->code!=REL_X&&event->code!=REL_Y))continue;
		if(event->code==REL_X)dx=window_input_add_saturated(dx,event->value);
		else dy=window_input_add_saturated(dy,event->value);
		motion=*event;
		moved=true;
	}
	if(!moved||!pointer_target)goto replay;
	if(window_seat_get_state(pointer_target->seat,&state)!=0)goto replay;
	x=window_input_add_saturated(state.pointer_x,dx);
	y=window_input_add_saturated(state.pointer_y,dy);
	if(window_input_resolve_pointer_output(
		&pointer_target,frame->device,&motion,&x,&y,NULL
	)!=0)goto replay;
	(void)window_seat_route_pointer_position(
		pointer_target->seat,x,y,frame->device,&motion,true
	);
	replay:
	for(unsigned index=0;index<frame->count;index++){
		input_event_data*event=&frame->events[index];
		window_device*target;
		if(event->type==EV_REL&&(event->code==REL_X||event->code==REL_Y))continue;
		if(event->type==EV_SYN&&event->code==SYN_REPORT){
			if(pointer_target){
				(void)window_seat_route_input(pointer_target->seat,frame->device,event);
			}
			if(dial_target&&dial_target!=pointer_target){
				(void)window_seat_route_input(dial_target->seat,frame->device,event);
			}
			continue;
		}
		target=(event->type==EV_REL&&event->code==REL_DIAL)||
			(event->type==EV_ABS&&event->code==ABS_RUDDER)?dial_target:pointer_target;
		if(!target)continue;
		(void)window_seat_route_input(target->seat,frame->device,event);
	}
	mutex_unlock(&window_input_dispatch_lock);
	if(dial_target)window_device_release_output(dial_target);
	if(pointer_target)window_device_release_output(pointer_target);
}

static void window_input_process_touchpad_handoff(
	window_device**target_result,input_dev*device
){
	window_seat_touchpad_handoff handoff;
	window_device*target;
	int64_t x,y;
	bool crossed=false;
	int r;
	if(unlikely(!target_result||!(target=*target_result)||!device))return;
	if(!window_seat_take_touchpad_handoff(target->seat,device,&handoff))return;
	x=handoff.x,y=handoff.y;
	if((r=window_input_resolve_pointer_output(
		&target,device,&handoff.input,&x,&y,&crossed
	))!=0){
		(void)window_seat_accept_touchpad_handoff(target->seat,device,&handoff);
		return;
	}
	*target_result=target;
	if((r=window_seat_accept_touchpad_handoff(target->seat,device,&handoff))!=0){
		window_input_route_dropped(target,device,&handoff.input);
		return;
	}
	if(crossed)
		(void)window_seat_route_pointer_position(target->seat,x,y,device,&handoff.input,true);
}

static void window_input_process_frame(window_input_frame*frame){
	window_device*target;
	if(unlikely(!frame||!frame->device||!frame->count))return;
	if(frame->relative){
		window_input_process_relative(frame);
		return;
	}
	if(unlikely(!(target=window_input_acquire_target(frame->device,false,false)))){
		static unsigned missed;
		if(__atomic_fetch_add(&missed,1,__ATOMIC_RELAXED)<8U)
			log_verb("window-input: drop %s frame type=%u (no output)",
				frame->device->name?:"?",frame->events[0].type);
		return;
	}
#ifdef CONFIG_FULL_SELFTEST
	if(window_input_test_before_route)window_input_test_before_route(frame->device);
#endif
	if(unlikely(mutex_lock(&window_input_dispatch_lock)!=0)){
		window_device_release_output(target);
		return;
	}
	if(frame->suppress||window_input_touchpad_grabbed(frame->device)){
		frame->suppress=true;
		mutex_unlock(&window_input_dispatch_lock);
		window_device_release_output(target);
		return;
	}
	if(frame->dropped)window_input_route_dropped(target,frame->device,&frame->events[frame->count-1U]);
	else for(unsigned index=0;index<frame->count;index++){
		(void)window_seat_route_input(target->seat,frame->device,&frame->events[index]);
	}
	if(!frame->dropped)window_input_process_touchpad_handoff(&target,frame->device);
	mutex_unlock(&window_input_dispatch_lock);
	window_device_release_output(target);
}

/*
 * InputBindings (section 6): one entry per direct source, published from task
 * context after every change. Each change of source, target or current is
 * also logged once.
 */
typedef struct window_input_entry{
	input_dev*device;
	uint8_t kind;
	window_input_output target,current;
	unsigned down;
	bool grabbed;
	uint64_t dropped;
	bool log;
}window_input_entry;

static const char*window_input_kind_name(uint8_t kind){
	switch(kind){
	case WINDOW_INPUT_BIND_INVALID:return "invalid";
	case WINDOW_INPUT_BIND_PANEL:return "panel";
	case WINDOW_INPUT_BIND_CLIENT:return "client";
	default:return "none";
	}
}

static void window_input_entry_locked(window_input_source*source,window_input_entry*entry,bool log){
	entry->device=source->device;
	entry->kind=window_input_kind_locked(source);
	entry->target=source->target,entry->current=source->current;
	entry->down=(unsigned)__builtin_popcount(source->delivered_slots);
	entry->grabbed=source->grabbed_shown;
	entry->dropped=source->dropped_grab_edges;
	entry->log=false;
	if(log&&(!source->logged||source->logged_kind!=entry->kind||
		!window_input_same_output(source->logged_target,entry->target)||
		!window_input_same_output(source->logged_current,entry->current))){
		source->logged=true,source->logged_kind=entry->kind;
		source->logged_target=entry->target,source->logged_current=entry->current;
		entry->log=true;
	}
}

static void window_input_write_output(ipcbus_writer*writer,window_input_output output){
	if(!window_input_has_output(output)){ipcbus_write_null(writer);return;}
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"index");
	ipcbus_write_int(writer,output.index);
	ipcbus_write_key(writer,"serial");
	ipcbus_write_int(writer,(int64_t)MIN(output.serial,(uint64_t)INT64_MAX));
	ipcbus_write_map_end(writer);
}

static void window_input_write_entry(ipcbus_writer*writer,const window_input_entry*entry){
	input_dev*device=entry->device;
	input_record record={0};
	char path[256]="";
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"input");
	if(device->endpoint&&!input_endpoint_record_get(device->endpoint,&record))
		ipcbus_write_int(writer,(int64_t)MIN(record.id,(uint64_t)INT64_MAX));
	else ipcbus_write_null(writer);
	ipcbus_write_key(writer,"phys");
	if(device->dev&&of_node_full_name(&device->dev->of,path,sizeof(path))>=0)ipcbus_write_string(writer,path);
	else ipcbus_write_string(writer,device->phys?:"");
	ipcbus_write_key(writer,"panel");
	if(device->panel_fdt&&!fdt_get_path(device->panel_fdt,device->panel_node,path,sizeof(path)))
		ipcbus_write_string(writer,path);
	else ipcbus_write_null(writer);
	ipcbus_write_key(writer,"source");
	ipcbus_write_string(writer,window_input_kind_name(entry->kind));
	ipcbus_write_key(writer,"target_output");
	window_input_write_output(writer,entry->target);
	ipcbus_write_key(writer,"current_output");
	window_input_write_output(writer,entry->current);
	ipcbus_write_key(writer,"down");
	ipcbus_write_int(writer,entry->down);
	ipcbus_write_key(writer,"grabbed");
	ipcbus_write_bool(writer,entry->grabbed);
	ipcbus_write_key(writer,"dropped_grab_edges");
	ipcbus_write_int(writer,(int64_t)MIN(entry->dropped,(uint64_t)INT64_MAX));
	ipcbus_write_map_end(writer);
}

static void window_input_log_entry(const window_input_entry*entry){
	char line[160];
	snprintf(line,sizeof(line),"binding %s, target %d/%llu, current %d/%llu",
		window_input_kind_name(entry->kind),
		window_input_has_output(entry->target)?(int)entry->target.index:-1,(unsigned long long)entry->target.serial,
		window_input_has_output(entry->current)?(int)entry->current.index:-1,(unsigned long long)entry->current.serial);
	if(entry->device->dev)dev_info(entry->device->dev,"%s: %s",entry->device->name?:"input",line);
	else log_info("%s: %s",entry->device->name?:"input",line);
}

/* Publications are serialized, so a later snapshot is never overwritten by an earlier one. */
static mutex window_input_publish_lock=mutex_initiator("window-input-publish");
static void window_input_publish_locked(void);

static void window_input_publish(void){
	mutex_lock_uninterruptible(&window_input_publish_lock);
	window_input_publish_locked();
	mutex_unlock(&window_input_publish_lock);
}

static void window_input_publish_locked(void){
	window_input_entry*entries=NULL;
	size_t capacity=0,count=0;
	uintn_t flags;
	for(;;){
		size_t needed=0;
		flags=spinlock_lock_irqsave(&window_input_lock);
		for(size_t index=0;index<window_input_source_capacity;index++)
			if(window_input_sources[index].used&&window_input_sources[index].direct)needed++;
		if(needed<=capacity){
			for(size_t index=0;index<window_input_source_capacity&&count<capacity;index++){
				window_input_source*source=&window_input_sources[index];
				if(!source->used||!source->direct||input_device_get(source->device))continue;
				window_input_entry_locked(source,&entries[count++],true);
			}
			spinlock_unlock_irqrestore(&window_input_lock,flags);
			break;
		}
		spinlock_unlock_irqrestore(&window_input_lock,flags);
		free(entries);
		capacity=needed;
		if(!(entries=zalloc(capacity*sizeof(*entries))))return;
	}
	ipcbus_writer writer;
	const void*data=NULL;
	size_t length=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_array_begin(&writer);
	for(size_t index=0;index<count;index++){
		if(entries[index].log)window_input_log_entry(&entries[index]);
		window_input_write_entry(&writer,&entries[index]);
		input_device_put(entries[index].device);
	}
	ipcbus_write_array_end(&writer);
	if(!ipcbus_writer_finish(&writer,&data,&length)&&window_input_bindings_property)
		(void)ipcbus_kproperty_set(window_input_bindings_property,data,length);
	ipcbus_writer_fini(&writer);
	__atomic_add_fetch(&window_input_publishes,1,__ATOMIC_RELAXED);
	free(entries);
}

static void window_input_observe(input_dev*device,window_device*target,const input_event_data*event,bool synthetic){
	window_input_observer observer=__atomic_load_n(&window_input_test_observer,__ATOMIC_ACQUIRE);
	if(observer)observer(device,target->index,target->serial,event,synthetic);
}

/*
 * The worker applies resets and grab edges before any frame: one edge, or one
 * reset, at a time, each followed by one publication. A reset releases every
 * contact delivered to current (the seat cancels them on SYN_DROPPED), sets
 * down to 0, drops the older frames by their epoch, and applies the target.
 */
static void window_input_process_resets(void){
	for(;;){
		window_input_output release=WINDOW_INPUT_IDENTITY_NONE;
		input_dev*device=NULL;
		uintn_t flags=spinlock_lock_irqsave(&window_input_lock);
		for(size_t index=0;index<window_input_source_capacity&&!device;index++){
			window_input_source*source=&window_input_sources[index];
			if(!source->used||!source->direct)continue;
			if(source->epoch==source->handled_epoch&&!source->edge_count)continue;
			if(source->edge_count){
				window_input_grab_edge edge=source->edges[source->edge_head];
				source->edge_head=(source->edge_head+1U)%WINDOW_INPUT_GRAB_EDGES;
				source->edge_count--;
				if(edge.seq>source->grab_seq_handled)source->grab_seq_handled=edge.seq;
				source->grabbed_shown=edge.grabbed;
			}
			if(source->delivered_slots||source->report_open)release=source->current;
			source->delivered_slots=0,source->report_open=false;
			source->handled_epoch=source->epoch;
			source->current=source->target;
			if(input_device_get(source->device)==0)device=source->device;
		}
		spinlock_unlock_irqrestore(&window_input_lock,flags);
		if(!device)return;
		window_device*target=window_input_acquire_identity(release);
		if(target){
			input_event_data cancel={.timestamp_ms=timer_read_milliseconds(),.type=EV_SYN,.code=SYN_DROPPED};
			(void)window_seat_route_input(target->seat,device,&cancel);
			window_input_observe(device,target,&cancel,true);
			window_device_release_output(target);
		}
		input_device_put(device);
		window_input_publish();
	}
}

/* The delivery barrier (section 3.2): checked when a frame is picked and again at the linearisation point. */
static bool window_input_frame_current_locked(const window_input_source*source,const window_input_frame*frame){
	return frame->epoch>=source->epoch&&frame->grab_seq>=source->grab_seq_handled&&!source->grab_blocked;
}

static window_input_output window_input_route_output_locked(window_input_source*source){
	if(source->delivered_slots||source->report_open)return source->current;
	source->current=source->target;
	return source->target;
}

static void window_input_process_direct(window_input_frame*frame){
	window_input_source*source;
	window_input_output output;
	window_device*target;
	uint32_t slots;
	unsigned slot;
	bool open,changed=false;
	uintn_t flags=spinlock_lock_irqsave(&window_input_lock);
	source=window_input_find_source_locked(frame->device);
	if(!source||!window_input_frame_current_locked(source,frame)){
		spinlock_unlock_irqrestore(&window_input_lock,flags);
		return;
	}
	output=window_input_route_output_locked(source);
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	/* No target and nothing down: waiting, the frame goes nowhere. */
	if(!(target=window_input_acquire_identity(output)))return;
	flags=spinlock_lock_irqsave(&window_input_lock);
	source=window_input_find_source_locked(frame->device);
	/*
	 * The linearisation point checks only the epoch, the grab sequence and the
	 * block (section 3.2). A frame that passes goes to the output acquired for
	 * it: current follows that output, which a retarget can only have moved
	 * while nothing was down, and the report is held open, so no retarget
	 * moves current while the frame is delivered.
	 */
	bool deliver=source&&window_input_frame_current_locked(source,frame);
	if(deliver){
		if(!window_input_same_output(source->current,output))source->current=output;
		for(unsigned index=0;index<frame->count;index++)
			if(!(frame->events[index].type==EV_SYN&&frame->events[index].code==SYN_REPORT))
				source->report_open=true;
	}
	slots=source?source->delivered_slots:0,slot=source?source->delivery_slot:0;
	open=source?source->report_open:false;
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	if(!deliver){
		window_device_release_output(target);
		return;
	}
	bool tracking=input_test_capability(frame->device,EV_ABS,ABS_MT_TRACKING_ID);
	for(unsigned index=0;index<frame->count;index++){
		const input_event_data*event=&frame->events[index];
		if(event->type==EV_ABS&&event->code==ABS_MT_SLOT&&event->value>=0&&event->value<32)slot=(unsigned)event->value;
		else if(event->type==EV_ABS&&event->code==ABS_MT_TRACKING_ID){
			if(event->value>=0)slots|=(uint32_t)BIT(slot);
			else slots&=~(uint32_t)BIT(slot);
		}else if(!tracking&&event->type==EV_KEY&&event->code==BTN_TOUCH){
			if(event->value)slots|=1U;
			else slots&=~1U;
		}
		open=!(event->type==EV_SYN&&event->code==SYN_REPORT);
		(void)window_seat_route_input(target->seat,frame->device,event);
		window_input_observe(frame->device,target,event,false);
		window_input_delivery_hook hook=__atomic_load_n(&window_input_test_delivery,__ATOMIC_ACQUIRE);
		if(hook)hook(frame->device,event);
	}
	window_device_release_output(target);
	flags=spinlock_lock_irqsave(&window_input_lock);
	source=window_input_find_source_locked(frame->device);
	/*
	 * The delivered state belongs to the output the frame went to, by identity.
	 * It is recorded while current is still that output, also when a grab or a
	 * reset arrived during the delivery: that reset, applied next by this
	 * worker, then releases what the seat received. When the output went away
	 * meanwhile, current is no longer it and its seat released the contacts:
	 * nothing is recorded, so another output's state is never overwritten.
	 */
	if(source&&window_input_same_output(source->current,output)){
		changed=__builtin_popcount(source->delivered_slots)!=__builtin_popcount(slots);
		source->delivered_slots=slots,source->delivery_slot=slot,source->report_open=open;
		/* down reached 0 at a report boundary: a pending target takes over. */
		if(!slots&&!open&&!window_input_same_output(source->current,source->target)){
			source->current=source->target;
			changed=true;
		}
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	if(changed)window_input_publish();
}

/*
 * The input core's grab edges, one at a time in seq order, possibly under the
 * caller's spinlock: only window_input_lock is taken, and nothing sleeps.
 * Every edge is a reset; blocked follows the edge's own state.
 */
static void window_input_grab_changed(input_dev*device,uint64_t seq,bool grabbed,uint32_t lost,void*data){
	window_input_source*source;
	bool wake=false;
	(void)data;
	uintn_t flags=spinlock_lock_irqsave(&window_input_lock);
	if((source=window_input_find_source_locked(device))&&source->direct){
		window_input_reset_locked(source);
		source->grab_blocked=grabbed;
		if(source->edge_count==WINDOW_INPUT_GRAB_EDGES){
			source->edge_head=(source->edge_head+1U)%WINDOW_INPUT_GRAB_EDGES;
			source->edge_count--;
			source->dropped_grab_edges++;
		}
		unsigned at=(source->edge_head+source->edge_count)%WINDOW_INPUT_GRAB_EDGES;
		source->edges[at]=(window_input_grab_edge){.seq=seq,.grabbed=grabbed};
		source->edge_count++;
		source->dropped_grab_edges+=lost;
		wake=true;
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	if(wake)wait_queue_wake(&window_input_wait);
}

int window_input_bind_direct(input_dev*device,unsigned index,uint64_t serial){
	window_input_source*source;
	window_device*windowdev;
	int r;
	if(unlikely(!device||index==WINDOW_INPUT_OUTPUT_NONE))RET(EINVAL);
	if(input_device_get(device))RET(ENODEV);
	if(!(windowdev=window_device_acquire_output(index))){input_device_put(device);RET(ENODEV);}
	if(windowdev->serial!=serial){
		window_device_release_output(windowdev);
		input_device_put(device);
		RET(ESTALE);
	}
	uintn_t flags=spinlock_lock_irqsave(&window_input_lock);
	if(!(source=window_input_find_source_locked(device)))r=ENODEV;
	else if(!source->direct)r=EINVAL;
	else{
		source->client_bound=true;
		source->client=(window_input_output){index,serial};
		(void)window_input_retarget_locked(source,WINDOW_INPUT_OUTPUT_NONE);
		r=0;
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	window_device_release_output(windowdev);
	input_device_put(device);
	if(!r){wait_queue_wake(&window_input_wait);window_input_publish();}
	return r;
}

int window_input_unbind_direct(input_dev*device){
	window_input_source*source;
	int r;
	if(unlikely(!device))RET(EINVAL);
	uintn_t flags=spinlock_lock_irqsave(&window_input_lock);
	if(!(source=window_input_find_source_locked(device))||!source->direct)r=ENOENT;
	else if(!source->client_bound)r=ENOENT;
	else{
		source->client_bound=false;
		source->client=WINDOW_INPUT_IDENTITY_NONE;
		(void)window_input_retarget_locked(source,WINDOW_INPUT_OUTPUT_NONE);
		r=0;
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	if(!r)window_input_publish();
	return r;
}

void window_input_test_set_observer(window_input_observer observer){
	__atomic_store_n(&window_input_test_observer,observer,__ATOMIC_RELEASE);
}

void window_input_test_set_delivery_hook(window_input_delivery_hook hook){
	__atomic_store_n(&window_input_test_delivery,hook,__ATOMIC_RELEASE);
}

void window_input_test_hold(bool held){
	uintn_t flags=spinlock_lock_irqsave(&window_input_lock);
	window_input_test_held=held;
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	wait_queue_wake(&window_input_wait);
}

bool window_input_test_idle(void){
	uintn_t flags=spinlock_lock_irqsave(&window_input_lock);
	bool idle=!window_input_frame_count&&!window_input_reset_pending&&!window_input_worker_busy;
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	return idle;
}

int window_input_test_binding(input_dev*device,window_input_binding_info*info){
	window_input_source*source;
	window_input_entry entry;
	int r=ENOENT;
	uintn_t flags=spinlock_lock_irqsave(&window_input_lock);
	if((source=window_input_find_source_locked(device))&&source->direct){
		window_input_entry_locked(source,&entry,false);
		*info=(window_input_binding_info){
			.kind=entry.kind,
			.target_index=entry.target.index,.target_serial=entry.target.serial,
			.current_index=entry.current.index,.current_serial=entry.current.serial,
			.down=entry.down,.grabbed=entry.grabbed,.dropped_grab_edges=entry.dropped,
		};
		r=0;
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	return r;
}

uint64_t window_input_test_publishes(void){
	return __atomic_load_n(&window_input_publishes,__ATOMIC_ACQUIRE);
}

static int window_input_worker(void*arg){
	window_input_frame frame;
	uintn_t flags;
	(void)arg;
	for(;;){
		flags=spinlock_lock_irqsave(&window_input_lock);
		/* A selftest holds the worker so that edges accumulate. */
		if(window_input_test_held){
			window_input_draining=false;
			(void)sched_handoff_wait(&window_input_wait,&window_input_lock,&flags,0);
			spinlock_unlock_irqrestore(&window_input_lock,flags);
			continue;
		}
		/* Resets and grab edges come before any frame. */
		if(window_input_reset_pending){
			window_input_reset_pending=false;
			window_input_worker_busy=true;
			spinlock_unlock_irqrestore(&window_input_lock,flags);
			window_input_process_resets();
			flags=spinlock_lock_irqsave(&window_input_lock);
			window_input_worker_busy=false;
			spinlock_unlock_irqrestore(&window_input_lock,flags);
			continue;
		}
		if(!window_input_frame_count){
			window_input_draining=false;
			(void)sched_handoff_wait(&window_input_wait,&window_input_lock,&flags,0);
			spinlock_unlock_irqrestore(&window_input_lock,flags);
			continue;
		}
		frame=window_input_frames[window_input_frame_head];
		memzero(&window_input_frames[window_input_frame_head],sizeof(window_input_frames[0]));
		window_input_frame_head=(window_input_frame_head+1U)%ARRAY_SIZE(window_input_frames);
		window_input_frame_count--;
		window_input_worker_busy=true;
		spinlock_unlock_irqrestore(&window_input_lock,flags);
		if(frame.direct)window_input_process_direct(&frame);
		else window_input_process_frame(&frame);
		flags=spinlock_lock_irqsave(&window_input_lock);
		window_input_worker_busy=false;
		spinlock_unlock_irqrestore(&window_input_lock,flags);
		input_device_put(frame.device);
	}
	return 0;
}

static void window_input_dispatch_event(
	input_dev*device,const input_event_data*event,uint64_t grab_seq,void*data
){
	window_input_source*source;
	bool wake=false;
	uintn_t flags;
	(void)data;
	if(unlikely(!device||!event))return;
	flags=spinlock_lock_irqsave(&window_input_lock);
	if((source=window_input_find_source_locked(device))){
		if(source->touchpad_grabbed){
			spinlock_unlock_irqrestore(&window_input_lock,flags);
			return;
		}
		if(source->relative||source->dial)wake=window_input_submit_report_locked(source,event);
		else if(source->direct)wake=window_input_submit_direct_locked(source,event,grab_seq);
		else wake=window_input_submit_event_locked(source,event);
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	if(wake)wait_queue_wake(&window_input_wait);
}

void window_input_event_data(input_dev*device,const input_event_data*event,void*data){
	window_input_dispatch_event(device,event,0,data);
}

static void window_input_remove_source_from_outputs(input_dev*device){
	size_t cursor=0;
	window_device*target;
	while((target=window_device_acquire_next_output(&cursor))){
		(void)window_seat_remove_input(target->seat,device);
		window_device_release_output(target);
	}
}

static void window_input_unassign_output_roles(
	window_device*windowdev,bool keyboards_only
){
	input_dev**devices=NULL;
	size_t capacity=0,count=0;
	uintn_t flags;
	if(unlikely(!windowdev||!windowdev->seat))return;
	flags=spinlock_lock_irqsave(&window_input_lock);
	for(size_t index=0;index<window_input_source_capacity;index++){
		window_input_source*source=&window_input_sources[index];
		if(source->used&&(!keyboards_only||source->keyboard))capacity++;
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	if(!capacity||unlikely(!(devices=zalloc(capacity*sizeof(*devices)))))return;
	flags=spinlock_lock_irqsave(&window_input_lock);
	for(size_t index=0;index<window_input_source_capacity&&count<capacity;index++){
		window_input_source*source=&window_input_sources[index];
		if(source->used&&(!keyboards_only||source->keyboard)&&
			input_device_get(source->device)==0)devices[count++]=source->device;
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	for(size_t index=0;index<count;index++){
		(void)window_seat_unassign_input(windowdev->seat,devices[index]);
		input_device_put(devices[index]);
	}
	free(devices);
}

/* A direct source's binding after it connects, with a warning for a panel that does not resolve. */
static void window_input_bind_connected(input_dev*device){
	window_input_source*source;
	bool invalid=false,direct=false;
	uintn_t flags=spinlock_lock_irqsave(&window_input_lock);
	if((source=window_input_find_source_locked(device))&&source->direct){
		direct=true;
		(void)window_input_retarget_locked(source,WINDOW_INPUT_OUTPUT_NONE);
		if(source->dt_kind==WINDOW_INPUT_BIND_INVALID&&!source->panel_warned)invalid=source->panel_warned=true;
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	if(invalid){
		if(device->dev)dev_warn(device->dev,"%s: its panel does not resolve; its touches go nowhere",device->name?:"input");
		else log_warn("%s: its panel does not resolve; its touches go nowhere",device->name?:"input");
	}
	if(direct)window_input_publish();
}

static int window_input_connect(input_dev*device,void*data){
	window_device*target;
	size_t cursor=0;
	int r;
	(void)data;
	if((r=window_input_add_source(device))!=0)return r;
	while((target=window_device_acquire_next_output(&cursor))){
		r=window_seat_add_input(target->seat,device);
		window_device_release_output(target);
		if(r)goto fail;
	}
	window_input_bind_connected(device);
	if(device->kind==INPUT_DEVICE_KEYBOARD)window_device_manager_keyboards_changed();
	window_device_manager_input_capabilities_changed();
	return 0;
	fail:
	window_input_remove_source_from_outputs(device);
	window_input_remove_source(device);
	return r;
}

int window_input_add_output(window_device*windowdev){
	input_dev**sources=NULL;
	size_t capacity=0,count=0;
	uintn_t flags;
	int r=0;
	if(unlikely(!windowdev||!windowdev->seat))RET(EINVAL);
	for(;;){
		flags=spinlock_lock_irqsave(&window_input_lock);
		if(window_input_source_count<=capacity){
			count=0;
			for(size_t index=0;index<window_input_source_capacity;index++){
				window_input_source*source=&window_input_sources[index];
				if(source->used&&!source->touchpad_grabbed&&
					input_device_get(source->device)==0)
					sources[count++]=source->device;
			}
			spinlock_unlock_irqrestore(&window_input_lock,flags);
			break;
		}
		capacity=window_input_source_count;
		spinlock_unlock_irqrestore(&window_input_lock,flags);
		if(capacity>SIZE_MAX/sizeof(*sources)){
			free(sources);
			RET(EOVERFLOW);
		}
		free(sources);
		if(unlikely(!(sources=zalloc(capacity*sizeof(*sources)))))RET(ENOMEM);
	}
	for(size_t index=0;index<count;index++)
		if((r=window_seat_add_input(windowdev->seat,sources[index]))!=0)break;
	if(r)for(size_t index=0;index<count;index++)
		(void)window_seat_remove_input(windowdev->seat,sources[index]);
	for(size_t index=0;index<count;index++)input_device_put(sources[index]);
	free(sources);
	return r;
}

/* A new output may be the one a source's panel, or its first output, names. Call once it is published. */
void window_input_retarget_outputs(void){
	uintn_t flags=spinlock_lock_irqsave(&window_input_lock);
	bool changed=window_input_retarget_all_locked(WINDOW_INPUT_OUTPUT_NONE);
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	if(changed){wait_queue_wake(&window_input_wait);window_input_publish();}
}

static void window_input_disconnect(input_dev*device,void*data){
	bool direct;
	(void)data;
	uintn_t flags=spinlock_lock_irqsave(&window_input_lock);
	window_input_source*source=window_input_find_source_locked(device);
	direct=source&&source->direct;
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	window_input_remove_source_from_outputs(device);
	window_input_remove_source(device);
	if(direct)window_input_publish();
	if(device->kind==INPUT_DEVICE_KEYBOARD)window_device_manager_keyboards_changed();
	window_device_manager_input_capabilities_changed();
}

static void window_input_attach(input_dev*device,void*data){
	size_t cursor=0;
	window_device*target;
	window_input_source*source;
	bool known;
	uintn_t flags;
	(void)data;
	if(!device)return;
	flags=spinlock_lock_irqsave(&window_input_lock);
	source=window_input_find_source_locked(device);
	known=source!=NULL;
	if(source&&device->detached){
		source->output_index=WINDOW_INPUT_OUTPUT_NONE;
		source->preferred_index=WINDOW_INPUT_OUTPUT_NONE;
		source->role_deferred_output=WINDOW_INPUT_OUTPUT_NONE;
		window_input_generation++;
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	if(device->detached)
		while((target=window_device_acquire_next_output(&cursor))){
			(void)window_seat_unassign_input(target->seat,device);
			window_device_release_output(target);
		}
	else if(known&&(target=window_input_acquire_target(device,false,false)))
		window_device_release_output(target);
	if(device->kind==INPUT_DEVICE_KEYBOARD)window_device_manager_keyboards_changed();
	window_device_manager_input_capabilities_changed();
}

static void window_input_reset_absolute_dials(void){
	size_t cursor=0;
	window_device*windowdev;
	while((windowdev=window_device_acquire_next_output(&cursor))){
		window_seat_reset_absolute_dials(windowdev->seat);
		window_device_release_output(windowdev);
	}
}

void window_input_remove_output(window_device*windowdev){
	uintn_t flags;
	if(unlikely(!windowdev))return;
	flags=spinlock_lock_irqsave(&window_input_lock);
	if(window_input_pointer_output==windowdev->index)
		window_input_pointer_output=WINDOW_INPUT_OUTPUT_NONE;
	if(window_input_focus_output==windowdev->index)
		window_input_focus_output=WINDOW_INPUT_OUTPUT_NONE;
	for(size_t index=0;index<window_input_source_capacity;index++){
		window_input_source*source=&window_input_sources[index];
		if(!source->used)continue;
		if(source->direct){
			/*
			 * current is removed: its seat releases the contacts, and the removal
			 * is a reset, so frames queued for it never reach the next target.
			 */
			if(source->current.index==windowdev->index){
				source->current=WINDOW_INPUT_IDENTITY_NONE;
				source->delivered_slots=0,source->report_open=false;
				window_input_reset_locked(source);
			}
			continue;
		}
		if(source->preferred_index==windowdev->index){
			source->preferred_index=WINDOW_INPUT_OUTPUT_NONE;
			source->explicit_binding=false;
		}
		if(source->role_deferred_output==windowdev->index)
			source->role_deferred_output=WINDOW_INPUT_OUTPUT_NONE;
		if(source->output_index!=windowdev->index)continue;
		source->output_index=WINDOW_INPUT_OUTPUT_NONE;
	}
	bool changed=window_input_retarget_all_locked(windowdev->index);
	bool reset=window_input_reset_pending;
	window_input_generation++;
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	window_input_unassign_output_roles(windowdev,false);
	if(reset)wait_queue_wake(&window_input_wait);
	if(changed)window_input_publish();
}

void window_input_focus_changed(window_device*windowdev,bool focused){
	window_device*current,*old=NULL;
	unsigned old_index=WINDOW_INPUT_OUTPUT_NONE;
	bool changed=false;
	uintn_t flags;
	if(unlikely(!windowdev))return;
	current=window_device_acquire_output(windowdev->index);
	if(current!=windowdev){
		if(current)window_device_release_output(current);
		return;
	}
	flags=spinlock_lock_irqsave(&window_input_lock);
	if(focused){
		if(window_input_focus_output!=windowdev->index){
			old_index=window_input_focus_output;
			window_input_focus_output=windowdev->index;
			window_input_generation++;
			changed=true;
		}
	}else if(window_input_focus_output==windowdev->index){
		window_input_focus_output=WINDOW_INPUT_OUTPUT_NONE;
		window_input_generation++;
		changed=true;
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	if(old_index!=WINDOW_INPUT_OUTPUT_NONE&&(old=window_device_acquire_output(old_index))){
		window_input_unassign_output_roles(old,true);
		(void)window_seat_clear_keyboard_focus(old->seat);
		window_device_release_output(old);
	}
	if(!focused&&old_index==WINDOW_INPUT_OUTPUT_NONE)
		window_input_unassign_output_roles(windowdev,true);
	if(changed)window_input_reset_absolute_dials();
	window_device_release_output(current);
}

int window_input_bind_output(input_dev*device,unsigned output_index){
	window_device*target,*confirmed,*old=NULL;
	window_input_source*source;
	unsigned old_index=WINDOW_INPUT_OUTPUT_NONE;
	bool pointer=false;
	uintn_t flags;
	int r=0;
	if(unlikely(!device||output_index==WINDOW_INPUT_OUTPUT_NONE))RET(EINVAL);
	if((r=input_device_get(device))!=0)return r;
	if((r=window_input_add_source(device))!=0){
		input_device_put(device);
		return r;
	}
	/* A direct source binds by identity: the output now at that index. */
	flags=spinlock_lock_irqsave(&window_input_lock);
	source=window_input_find_source_locked(device);
	bool direct=source&&source->direct;
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	if(direct){
		window_device*current=window_device_acquire_output(output_index);
		uint64_t serial=current?current->serial:0;
		if(current)window_device_release_output(current);
		r=current?window_input_bind_direct(device,output_index,serial):ENODEV;
		input_device_put(device);
		return r;
	}
	if(unlikely(!(target=window_device_acquire_output(output_index)))){
		input_device_put(device);
		RET(ENODEV);
	}
	if((r=window_seat_add_input(target->seat,device))!=0){
		window_device_release_output(target);
		input_device_put(device);
		return r;
	}
	flags=spinlock_lock_irqsave(&window_input_lock);
	confirmed=window_device_acquire_output(output_index);
	if(unlikely(confirmed!=target))r=ENODEV;
	else if(unlikely(!(source=window_input_find_source_locked(device))))r=ENODEV;
	else if(unlikely(!source->pointer&&!source->direct))r=EINVAL;
	else if(unlikely(source->direct&&source->active_slots))r=EBUSY;
	else{
		old_index=source->output_index;
		pointer=source->pointer;
		source->preferred_index=output_index;
		source->output_index=output_index;
		source->explicit_binding=true;
		source->blocked=false;
		if(source->relative)window_input_pointer_output=output_index;
		window_input_generation++;
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	if(confirmed)window_device_release_output(confirmed);
	if(!r&&pointer&&old_index!=WINDOW_INPUT_OUTPUT_NONE&&old_index!=output_index)
		old=window_device_acquire_output(old_index);
	if(old){
		(void)window_seat_unassign_input(old->seat,device);
		(void)window_seat_depart_pointer(old->seat,device,NULL);
		window_device_release_output(old);
	}
	if(!r)(void)window_seat_assign_input(target->seat,device);
	window_device_release_output(target);
	input_device_put(device);
	return r;
}

int window_input_bound_output(input_dev*device,unsigned*output_index){
	window_input_source*source;
	uintn_t flags;
	int r=ENOENT;
	if(unlikely(!device||!output_index))RET(EINVAL);
	flags=spinlock_lock_irqsave(&window_input_lock);
	source=window_input_find_source_locked(device);
	if(source&&source->explicit_binding){
		*output_index=source->preferred_index;
		r=0;
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	return r;
}

int window_input_unbind_output(input_dev*device){
	window_device*old=NULL;
	window_input_source*source;
	unsigned old_index=WINDOW_INPUT_OUTPUT_NONE;
	bool pointer=false,relative=false;
	uintn_t flags;
	int r;
	if(unlikely(!device))RET(EINVAL);
	if((r=input_device_get(device))!=0)return r;
	flags=spinlock_lock_irqsave(&window_input_lock);
	source=window_input_find_source_locked(device);
	bool direct=source&&source->direct;
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	if(direct){
		r=window_input_unbind_direct(device);
		input_device_put(device);
		return r;
	}
	flags=spinlock_lock_irqsave(&window_input_lock);
	if(unlikely(!(source=window_input_find_source_locked(device))))r=ENOENT;
	else if(unlikely(!source->explicit_binding))r=ENOENT;
	else if(unlikely(source->direct&&source->active_slots))r=EBUSY;
	else{
		old_index=source->output_index;
		pointer=source->pointer;
		relative=source->relative;
		source->preferred_index=WINDOW_INPUT_OUTPUT_NONE;
		source->output_index=WINDOW_INPUT_OUTPUT_NONE;
		source->explicit_binding=false;
		source->blocked=false;
		if(relative&&window_input_pointer_output==old_index)
			window_input_pointer_output=WINDOW_INPUT_OUTPUT_NONE;
		window_input_generation++;
		r=0;
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	if(!r&&pointer&&old_index!=WINDOW_INPUT_OUTPUT_NONE)
		old=window_device_acquire_output(old_index);
	if(old){
		(void)window_seat_unassign_input(old->seat,device);
		(void)window_seat_depart_pointer(old->seat,device,NULL);
		window_device_release_output(old);
	}
	input_device_put(device);
	return r;
}

static bool window_input_touchpad_id_equal(
	const input_dev*device,const input_id*source_id
){
	return device&&source_id&&(
		device->kind==INPUT_DEVICE_TOUCHPAD||
		device->kind==INPUT_DEVICE_TOUCHSCREEN
	)&&device->id.bustype==source_id->bustype&&
		device->id.vendor==source_id->vendor&&
		device->id.product==source_id->product&&
		device->id.version==source_id->version;
}

static int window_input_restore_source(input_dev*device){
	window_device*target;
	size_t cursor=0;
	int r=0;
	while((target=window_device_acquire_next_output(&cursor))){
		int current=window_seat_add_input(target->seat,device);
		window_device_release_output(target);
		if(current&&!r)r=current;
	}
	return r;
}

void window_input_release_touchpads(const void*owner){
	uintn_t flags;
	if(!owner||mutex_lock_uninterruptible(&window_input_dispatch_lock))return;
	for(size_t index=0;;index++){
		input_dev*device=NULL;
		flags=spinlock_lock_irqsave(&window_input_lock);
		if(index>=window_input_source_capacity){
			spinlock_unlock_irqrestore(&window_input_lock,flags);
			break;
		}
		window_input_source*source=&window_input_sources[index];
		if(source->used&&source->touchpad_grabbed&&source->touchpad_owner==owner&&
			!input_device_get(source->device)){
			device=source->device;
			source->touchpad_grabbed=false;
			source->touchpad_owner=NULL;
			window_input_generation++;
		}
		spinlock_unlock_irqrestore(&window_input_lock,flags);
		if(!device)continue;
		(void)window_input_restore_source(device);
		input_device_put(device);
	}
	mutex_unlock(&window_input_dispatch_lock);
}

int window_input_set_touchpad_grab(
	const input_id*source_id,bool grabbed
){
	return window_input_set_touchpad_grab_owned(source_id,grabbed,NULL);
}

int window_input_set_touchpad_grab_owned(
	const input_id*source_id,bool grabbed,const void*owner
){
	input_dev*device=NULL;
	window_input_source*source;
	uintn_t flags;
	int r;
	if(!source_id)RET(EINVAL);
	if((r=mutex_lock(&window_input_dispatch_lock))!=0)return r;
	flags=spinlock_lock_irqsave(&window_input_lock);
	for(size_t index=0;index<window_input_source_capacity;index++){
		source=&window_input_sources[index];
		if(source->used&&window_input_touchpad_id_equal(source->device,source_id)){
			device=source->device;
			if((r=input_device_get(device))!=0){
				spinlock_unlock_irqrestore(&window_input_lock,flags);
				mutex_unlock(&window_input_dispatch_lock);
				return r;
			}
			/* A client's grab is its alone; the kernel's own callers pass no owner. */
			r=owner&&source->touchpad_grabbed&&source->touchpad_owner&&source->touchpad_owner!=owner?EBUSY:0;
			if(!r){
				if(!grabbed)source->touchpad_owner=NULL;
				else if(owner)source->touchpad_owner=owner;
			}
			if(r||source->touchpad_grabbed==grabbed){
				spinlock_unlock_irqrestore(&window_input_lock,flags);
				input_device_put(device);
				mutex_unlock(&window_input_dispatch_lock);
				return r;
			}
			source->touchpad_grabbed=grabbed;
			window_input_generation++;
			if(grabbed)for(unsigned queued=0;queued<window_input_frame_count;queued++){
				unsigned frame_index=(window_input_frame_head+queued)%
					ARRAY_SIZE(window_input_frames);
				if(window_input_frames[frame_index].device==device)
					window_input_frames[frame_index].suppress=true;
			}
			break;
		}
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	if(!device){
		mutex_unlock(&window_input_dispatch_lock);
		RET(ENOENT);
	}
	if(grabbed){
		window_input_remove_source_from_outputs(device);
		r=0;
	}else r=window_input_restore_source(device);
	input_device_put(device);
	mutex_unlock(&window_input_dispatch_lock);
	return r;
}

static input_handler window_input_handler={
	.match=window_input_match,
	.connect=window_input_connect,
	.disconnect=window_input_disconnect,
	.attach=window_input_attach,
	.event_data=window_input_event_data,
	.event_seq=window_input_dispatch_event,
	.grab_changed=window_input_grab_changed,
};

#define WINDOW_INPUT_LED_DEVICES 16U

void window_input_set_leds(uint32_t locks){
	static const struct{
		unsigned code;
		uint32_t lock;
	}leds[]={
		{LED_CAPSL,WINDOW_LOCK_CAPS},
		{LED_NUML,WINDOW_LOCK_NUM},
		{LED_SCROLLL,WINDOW_LOCK_SCROLL},
	};
	input_dev*devices[WINDOW_INPUT_LED_DEVICES];
	size_t count=0;
	uintn_t flags=spinlock_lock_irqsave(&window_input_lock);
	for(size_t index=0;index<window_input_source_capacity&&count<ARRAY_SIZE(devices);index++){
		window_input_source*source=&window_input_sources[index];
		if(source->used&&input_test_capability(source->device,EV_LED,LED_CAPSL)&&input_device_get(source->device)==0)
			devices[count++]=source->device;
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	/* Outside the lock: a keyboard may sleep in its LED output (an I2C command). */
	for(size_t index=0;index<count;index++){
		for(size_t led=0;led<ARRAY_SIZE(leds);led++)
			if(input_test_capability(devices[index],EV_LED,leds[led].code))
				input_inject_event(devices[index],&window_input_handler,EV_LED,leds[led].code,!!(locks&leds[led].lock));
		input_inject_event(devices[index],&window_input_handler,EV_SYN,SYN_REPORT,0);
		input_device_put(devices[index]);
	}
}

/* BindInput and UnbindInput name the input by its /kernel/input/<id> object. */
static input_dev*window_input_bus_device(ipcbus_view request,input_endpoint**endpoint){
	int64_t id;
	*endpoint=NULL;
	if(!ipcbus_view_int(ipcbus_view_get(request,"input"),&id)||id<0)return NULL;
	if(!(*endpoint=input_endpoint_get_by_id((uint64_t)id)))return NULL;
	return input_endpoint_device(*endpoint);
}

/* Both methods answer with the source's new InputBindings entry. */
static int window_input_bus_reply(ipcbus_kcall*call,input_dev*device){
	window_input_source*source;
	window_input_entry entry;
	ipcbus_writer writer;
	const void*data=NULL;
	size_t length=0;
	bool found=false;
	int r;
	uintn_t flags=spinlock_lock_irqsave(&window_input_lock);
	if((source=window_input_find_source_locked(device))&&source->direct){
		window_input_entry_locked(source,&entry,false);
		found=true;
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	if(!found)return ENODEV;
	ipcbus_writer_init(&writer,NULL,0);
	window_input_write_entry(&writer,&entry);
	if((r=ipcbus_writer_finish(&writer,&data,&length))==0)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&writer);
	return r;
}

static int window_input_bus_bind(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call),output;
	input_endpoint*endpoint;
	input_dev*device=window_input_bus_device(request,&endpoint);
	int64_t index,serial;
	int r;
	(void)priv;
	output=ipcbus_view_get(request,"output");
	if(!device)r=ENODEV;
	else if(!ipcbus_view_int(ipcbus_view_get(output,"index"),&index)||
		!ipcbus_view_int(ipcbus_view_get(output,"serial"),&serial)||
		index<0||index>=(int64_t)WINDOW_INPUT_OUTPUT_NONE||serial<0)r=EINVAL;
	else r=window_input_bind_direct(device,(unsigned)index,(uint64_t)serial);
	if(!r)r=window_input_bus_reply(call,device);
	/* input_endpoint_device() returned a held reference to the device. */
	if(device)input_device_put(device);
	if(endpoint)input_endpoint_put(endpoint);
	return r?-r:0;
}

static int window_input_bus_unbind(ipcbus_kcall*call,void*priv){
	input_endpoint*endpoint;
	input_dev*device=window_input_bus_device(ipcbus_kcall_request(call),&endpoint);
	int r;
	(void)priv;
	r=device?window_input_unbind_direct(device):ENODEV;
	if(!r)r=window_input_bus_reply(call,device);
	/* input_endpoint_device() returned a held reference to the device. */
	if(device)input_device_put(device);
	if(endpoint)input_endpoint_put(endpoint);
	return r?-r:0;
}

/* InputBindings is read-only and watchable; BindInput and UnbindInput are root only. */
static void window_input_bus_init(void){
	ipcbus_writer writer;
	ipcbus_kmethod*method;
	const void*data=NULL;
	size_t length=0;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_array_begin(&writer);
	ipcbus_write_array_end(&writer);
	if((r=ipcbus_writer_finish(&writer,&data,&length))==0)
		r=ipcbus_kproperty_create_mode(WINDOW_INPUT_BUS_ROOT,"InputBindings",0,0444,data,length,NULL,NULL,
			&window_input_bindings_property);
	ipcbus_writer_fini(&writer);
	if(r)log_warn("InputBindings: %s",strerror(r));
	r=ipcbus_kmethod_create_group(WINDOW_INPUT_BUS_ROOT,"BindInput",0,0,0700,window_input_bus_bind,NULL,&method);
	if(r)log_warn("BindInput: %s",strerror(r));
	r=ipcbus_kmethod_create_group(WINDOW_INPUT_BUS_ROOT,"UnbindInput",0,0,0700,window_input_bus_unbind,NULL,&method);
	if(r)log_warn("UnbindInput: %s",strerror(r));
}

static void window_input_init(void){
	int r;
	window_input_bus_init();
	window_input_task=task_create_kernel_ex(
		"window-input",window_input_worker,NULL,TASK_PRIORITY_DEFAULT,false
	);
	if(unlikely(!window_input_task)){
		log_warn("failed to create window input worker: %s",strerror(errno?:ENOMEM));
		return;
	}
	if((r=task_start(window_input_task))!=0){
		log_warn("failed to start window input worker: %s",strerror(r));
		task_free(window_input_task);
		window_input_task=NULL;
		return;
	}
	r=input_register_handler(&window_input_handler);
	if(r&&r!=EEXIST)log_warn("failed to register window input handler: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(window_input_init);
