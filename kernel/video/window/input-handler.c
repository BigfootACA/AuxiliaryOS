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
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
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

typedef struct window_input_source window_input_source;
typedef struct window_input_frame window_input_frame;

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
	bool blocked;
	bool repeat_sync_pending;
	bool used;
};

struct window_input_frame{
	input_dev*device;
	input_event_data events[WINDOW_INPUT_FRAME_EVENTS];
	unsigned count;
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
	if(direct)return false;
	if(device->kind==INPUT_DEVICE_GAMEPAD)return false;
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
		if(index==WINDOW_INPUT_OUTPUT_NONE&&!source->explicit_binding)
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
		free(retired);
		retired=NULL;
		if(r!=EAGAIN){
			free(replacement);
			return r;
		}
		free(replacement);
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
		if(unlikely(!(replacement=zalloc(replacement_capacity*sizeof(*replacement)))))RET(ENOMEM);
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

static int window_input_worker(void*arg){
	window_input_frame frame;
	uintn_t flags;
	(void)arg;
	for(;;){
		flags=spinlock_lock_irqsave(&window_input_lock);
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
		spinlock_unlock_irqrestore(&window_input_lock,flags);
		window_input_process_frame(&frame);
		input_device_put(frame.device);
	}
	return 0;
}

void window_input_event_data(
	input_dev*device,const input_event_data*event,void*data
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
		else wake=window_input_submit_event_locked(source,event);
	}
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	if(wake)wait_queue_wake(&window_input_wait);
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

static void window_input_disconnect(input_dev*device,void*data){
	(void)data;
	window_input_remove_source_from_outputs(device);
	window_input_remove_source(device);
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
		if(source->preferred_index==windowdev->index){
			source->preferred_index=WINDOW_INPUT_OUTPUT_NONE;
			source->explicit_binding=false;
		}
		if(source->role_deferred_output==windowdev->index)
			source->role_deferred_output=WINDOW_INPUT_OUTPUT_NONE;
		if(source->output_index!=windowdev->index)continue;
		source->output_index=WINDOW_INPUT_OUTPUT_NONE;
		if(source->direct&&source->active_slots)source->blocked=true;
	}
	window_input_generation++;
	spinlock_unlock_irqrestore(&window_input_lock,flags);
	window_input_unassign_output_roles(windowdev,false);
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

int window_input_set_touchpad_grab(
	const input_id*source_id,bool grabbed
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
			if(source->touchpad_grabbed==grabbed){
				spinlock_unlock_irqrestore(&window_input_lock,flags);
				input_device_put(device);
				mutex_unlock(&window_input_dispatch_lock);
				return 0;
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

static void window_input_init(void){
	int r;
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
