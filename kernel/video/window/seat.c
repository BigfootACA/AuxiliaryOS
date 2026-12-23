/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Window input-seat lifetime, focus, and pointer-target management.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/spinlock.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/input/input.h>
#include<kernel/video/screen.h>
#include<kernel/video/seat.h>
#include"device-private.h"
#include"window-private.h"
#include"seat-private.h"

static uint64_t window_seat_next_attach_generation;

static int64_t window_seat_subtract_saturated(int64_t value,int64_t amount){
	if(amount>0&&value<INT64_MIN+amount)return INT64_MIN;
	if(amount<0&&value>INT64_MAX+amount)return INT64_MAX;
	return value-amount;
}

static int64_t window_seat_local_coordinate(int64_t global,int64_t origin,size_t border){
	int64_t local=window_seat_subtract_saturated(global,origin);
	if(border>(size_t)INT64_MAX)return INT64_MIN;
	return window_seat_subtract_saturated(local,(int64_t)border);
}

static bool window_seat_gesture_slot_owned_locked(
	const window_seat*seat,const window_seat_source*source,unsigned slot
){
	if(!seat||!source||slot>=ARRAY_SIZE(source->touches)||!seat->gesture.active)
		return false;
	for(unsigned index=0;index<ARRAY_SIZE(seat->gesture.contact_source);index++)
		if((seat->gesture.slots&BIT(index))&&
			seat->gesture.contact_source[index]==source&&
			seat->gesture.contact_slot[index]==slot)
			return true;
	return false;
}

bool window_seat_valid_locked(window_seat*seat){
	window_compositor*compositor=seat?seat->compositor:NULL;
	return compositor&&seat->registered&&compositor->registered&&compositor->seat==seat;
}

int window_seat_visible_info_locked(window_seat*seat,window*win,window_info*info){
	display_layer_info layer;
	window_compositor*compositor=seat->compositor;
	if(!window_valid_locked(win,compositor)||win->desktop!=compositor->active_desktop||!win->visible)return ENOENT;
	if(display_layer_get_info(win->layer,&layer)!=0||!layer.state.visible||!layer.state.opacity)return ENOENT;
	return window_info_from_layer(win,&layer,info);
}

int window_seat_window_info_locked(window_seat*seat,uint32_t id,window_info*info){
	window_compositor*compositor=seat?seat->compositor:NULL;
	display_layer_info layer;
	if(unlikely(!compositor||!info||id==WINDOW_SEAT_TARGET_NONE))return EINVAL;
	if(compositor->modal&&compositor->modal->id!=id)return ENOENT;
	for(window*win=compositor->windows;win;win=win->next){
		if(!window_valid_locked(win,compositor)||win->id!=id||win->desktop!=compositor->active_desktop||!win->visible)continue;
		/* A window awaiting its first frame keeps focus and input; only compose waits. */
		if(display_layer_get_info(win->layer,&layer)!=0||
			(!layer.state.visible&&!win->content_pending)||
			!layer.state.opacity)return ENOENT;
		return window_info_from_layer(win,&layer,info);
	}
	return ENOENT;
}

/* Where the focus is, and that what was held is gone: nothing later makes up for the loss of it. */
static bool window_seat_event_kept(const window_seat_event*event){
	switch(event->type){
	case WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_IN:
	case WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_OUT:
	case WINDOW_SEAT_EVENT_KEYBOARD_RESET:
	case WINDOW_SEAT_EVENT_POINTER_LEAVE:
	case WINDOW_SEAT_EVENT_POINTER_CANCEL:
	case WINDOW_SEAT_EVENT_TOUCH_CANCEL:
	case WINDOW_SEAT_EVENT_STYLUS_CANCEL:
		return true;
	case WINDOW_SEAT_EVENT_GAMEPAD:
		return event->input.type==EV_SYN&&event->input.code==SYN_DROPPED;
	case WINDOW_SEAT_EVENT_GESTURE:
		return event->gesture_kind==WINDOW_SEAT_GESTURE_RESET;
	default:return false;
	}
}

/* Drops the oldest motion of a full queue, or else its oldest event that need not be kept, or else its oldest. */
static void window_seat_make_room_locked(window_seat*seat){
	unsigned victim=0;
	bool found=false;
	for(unsigned offset=0;offset<seat->event_count;offset++){
		const window_seat_event*event=&seat->events[(seat->event_tail+offset)%ARRAY_SIZE(seat->events)];
		bool motion=event->type==WINDOW_SEAT_EVENT_POINTER_MOTION||
			event->type==WINDOW_SEAT_EVENT_TOUCH_MOTION||event->type==WINDOW_SEAT_EVENT_STYLUS_MOTION;
		if(!motion&&(found||window_seat_event_kept(event)))continue;
		victim=offset,found=true;
		if(motion)break;
	}
	for(;victim;victim--)
		seat->events[(seat->event_tail+victim)%ARRAY_SIZE(seat->events)]=
			seat->events[(seat->event_tail+victim-1U)%ARRAY_SIZE(seat->events)];
	seat->event_tail=(seat->event_tail+1U)%ARRAY_SIZE(seat->events);
	seat->event_count--;
}

bool window_seat_batch_add(window_seat_batch*batch,const window_seat_event*event){
	window_seat*seat=batch?batch->seat:NULL;
	unsigned index;
	if(unlikely(!batch||!event))return false;
	if(unlikely(!seat||seat->event_count>=ARRAY_SIZE(seat->events))){
		batch->overflow=true;
		if(!seat||!window_seat_event_kept(event))return false;
		window_seat_make_room_locked(seat);
	}
	index=(seat->event_tail+seat->event_count)%ARRAY_SIZE(seat->events);
	seat->events[index]=*event;
	seat->event_count++;
	batch->count++;
	return true;
}

window_seat_event window_seat_event_create(
	window_seat*seat,window_seat_event_type type,input_dev*source,
	const input_event_data*input
){
	window_seat_event event={
		.serial=++seat->next_serial,
		.type=type,
		.global_x=seat->pointer_x,
		.global_y=seat->pointer_y,
		.slot=UINT32_MAX,
		.locks=seat->locks,
	};
	if(source){
		event.source_id=source->id;
		event.source_kind=source->kind;
		event.has_source=true;
		for(size_t index=0;index<seat->source_capacity;index++){
			const window_seat_source*current=&seat->sources[index];
			if(current->used&&current->device==source){
				event.source_instance=current->source_instance;
				event.source_generation=current->source_generation;
				break;
			}
		}
	}
	if(input)event.input=*input;
	return event;
}

void window_seat_fill_target(
	window_seat_event*event,const window_info*target,
	int64_t global_x,int64_t global_y,uint32_t region
){
	if(unlikely(!event||!target))return;
	event->target=*target;
	event->global_x=global_x;
	event->global_y=global_y;
	event->local_x=window_seat_local_coordinate(global_x,target->config.x,target->config.border_width);
	event->local_y=window_seat_local_coordinate(global_y,target->config.y,target->config.border_width);
	event->region=region;
	event->has_target=true;
}

void window_seat_batch_arm_locked(window_seat*seat,window_seat_batch*batch){
	if(batch&&batch->count&&!seat->dispatching){
		seat->dispatching=true;
		batch->dispatch=true;
	}
}

void window_seat_dispatch(window_seat*seat,window_seat_batch*batch){
	window_seat_event_fn callback;
	window_compositor*compositor;
	window_seat_event event;
	void*data;
	uintn_t flags;
	if(unlikely(!seat||!batch||!batch->dispatch))return;
	callback=seat->event,data=seat->data,compositor=seat->compositor;
	for(;;){
		flags=spinlock_lock_irqsave(&compositor->lock);
		assert(seat->dispatching);
		if(!seat->event_count){
			seat->dispatching=false;
			spinlock_unlock_irqrestore(&compositor->lock,flags);
			break;
		}
		event=seat->events[seat->event_tail];
		seat->event_tail=(seat->event_tail+1U)%ARRAY_SIZE(seat->events);
		seat->event_count--;
		spinlock_unlock_irqrestore(&compositor->lock,flags);
		callback(seat,&event,data);
	}
}

void window_seat_focus_locked(
	window_seat*seat,const window_info*target,
	input_dev*source,const input_event_data*input,window_seat_batch*batch
){
	window_seat_event event;
	uint32_t id=target?target->config.id:WINDOW_SEAT_TARGET_NONE;
	if(target&&target->config.keyboard_focus_ignore)return;
	if(seat->keyboard_focus_valid&&seat->keyboard_focus_id==id){
		seat->keyboard_focus_info=*target;
		return;
	}
	if(seat->gesture.active)
		window_seat_gesture_reset_locked(seat,batch);
	seat->focus_generation++;
	if(!seat->focus_generation)seat->focus_generation++;
	window_seat_reset_absolute_dials_locked(seat);
	if(seat->keyboard_focus_valid){
		input_event_data reset={.type=EV_SYN,.code=SYN_DROPPED};
		for(size_t index=0;index<seat->source_capacity;index++){
			window_seat_source*current=&seat->sources[index];
			if(!current->used||!current->gamepad)continue;
			event=window_seat_event_create(
				seat,WINDOW_SEAT_EVENT_GAMEPAD,current->device,&reset
			);
			event.source_instance=current->source_instance;
			window_seat_fill_target(
				&event,&seat->keyboard_focus_info,
				seat->pointer_x,seat->pointer_y,0
			);
			(void)window_seat_batch_add(batch,&event);
		}
		event=window_seat_event_create(seat,WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_OUT,source,input);
		window_seat_fill_target(&event,&seat->keyboard_focus_info,seat->pointer_x,seat->pointer_y,0);
		(void)window_seat_batch_add(batch,&event);
	}
	seat->keyboard_focus_valid=false;
	seat->keyboard_focus_id=WINDOW_SEAT_TARGET_NONE;
	if(target){
		seat->keyboard_focus_info=*target;
		seat->keyboard_focus_id=id;
		seat->keyboard_focus_valid=true;
		event=window_seat_event_create(seat,WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_IN,source,input);
		window_seat_fill_target(&event,target,seat->pointer_x,seat->pointer_y,0);
		(void)window_seat_batch_add(batch,&event);
	}
	if(seat->gesture.active&&(
		seat->gesture.focus_generation!=seat->focus_generation||
		seat->gesture.focus_id!=seat->keyboard_focus_id))
		window_seat_gesture_reset_locked(seat,batch);
}

void window_seat_pointer_leave_locked(
	window_seat*seat,input_dev*source,
	const input_event_data*input,window_seat_batch*batch
){
	window_seat_event event;
	if(!seat->pointer_focus_valid)return;
	event=window_seat_event_create(seat,WINDOW_SEAT_EVENT_POINTER_LEAVE,source,input);
	window_seat_fill_target(
		&event,&seat->pointer_focus_info,
		seat->pointer_x,seat->pointer_y,seat->pointer_focus_region
	);
	(void)window_seat_batch_add(batch,&event);
	seat->pointer_focus_valid=false;
	seat->pointer_focus_id=WINDOW_SEAT_TARGET_NONE;
}

void window_seat_pointer_cancel_locked(
	window_seat*seat,input_dev*source,
	const input_event_data*input,window_seat_batch*batch
){
	window_seat_event event;
	if(seat->pointer_grab_valid){
		event=window_seat_event_create(seat,WINDOW_SEAT_EVENT_POINTER_CANCEL,source,input);
		window_seat_fill_target(
			&event,&seat->pointer_grab_info,
			seat->pointer_x,seat->pointer_y,seat->pointer_grab_region
		);
		(void)window_seat_batch_add(batch,&event);
	}
	for(size_t index=0;index<seat->source_capacity;index++){
		seat->sources[index].pressed_buttons=0;
		seat->sources[index].button_count=0;
	}
	seat->pointer_button_count=0;
	seat->pointer_grab_valid=false;
	seat->pointer_grab_id=WINDOW_SEAT_TARGET_NONE;
}

void window_seat_cancel_touch_locked(
	window_seat*seat,window_seat_source*source,unsigned slot,
	const input_event_data*input,window_seat_batch*batch
){
	window_seat_touch*touch=&source->touches[slot];
	window_seat_event event;
	if(!touch->delivered&&!touch->terminal_pending)return;
	event=window_seat_event_create(seat,WINDOW_SEAT_EVENT_TOUCH_CANCEL,source->device,input?:&touch->change);
	event.slot=slot;
	event.contact_generation=touch->contact_generation;
	if(touch->delivered_gesture){
		event.gesture=touch->delivered_gesture;
		event.gesture_source=touch->delivered_gesture_source;
		event.gesture_target=true;
	}
	window_seat_fill_target(
		&event,&touch->target_info,
		touch->x_valid?touch->global_x:seat->pointer_x,
		touch->y_valid?touch->global_y:seat->pointer_y,touch->region
	);
	(void)window_seat_batch_add(batch,&event);
	touch->delivered=false;
	touch->terminal_pending=false;
	touch->active=false;
	touch->target_valid=false;
	touch->target_id=WINDOW_SEAT_TARGET_NONE;
	touch->delivered_gesture=0;
	touch->delivered_gesture_source=NULL;
	if(seat->active_touches)seat->active_touches--;
}

void window_seat_validate_targets_locked(
	window_seat*seat,input_dev*source,
	const input_event_data*input,window_seat_batch*batch
){
	window_info info;
	bool desktop_changed=seat->desktop!=seat->compositor->active_desktop;
	if(desktop_changed)seat->desktop=seat->compositor->active_desktop;
	if(seat->gesture.active&&(
		seat->gesture.focus_generation!=seat->focus_generation||
		seat->gesture.focus_id!=seat->keyboard_focus_id||
		seat->gesture.locks!=seat->locks||desktop_changed))
		window_seat_gesture_reset_locked(seat,batch);
	if(seat->gesture.active&&seat->gesture.target_id!=WINDOW_SEAT_TARGET_NONE){
		window_info current;
		if(window_seat_window_info_locked(seat,seat->gesture.target_id,&current)!=0||
			current.generation!=seat->gesture.target_info.generation||
			current.frame!=seat->gesture.target_info.frame||
			current.config.x!=seat->gesture.target_info.config.x||
			current.config.y!=seat->gesture.target_info.config.y||
			current.config.width!=seat->gesture.target_info.config.width||
			current.config.height!=seat->gesture.target_info.config.height||
			!current.config.visible)
			window_seat_gesture_reset_locked(seat,batch);
	}
	if(seat->gesture.active){
		for(size_t source_index=0;source_index<seat->source_capacity;source_index++){
			window_seat_source*gesture_source=&seat->sources[source_index];
			if(!gesture_source->used)continue;
			for(unsigned slot=0;slot<ARRAY_SIZE(gesture_source->touches);slot++){
			window_seat_touch*touch=&gesture_source->touches[slot];
			window_info current;
			if(!window_seat_gesture_slot_owned_locked(
				seat,gesture_source,slot)||
				!touch->target_valid)continue;
			if(window_seat_window_info_locked(seat,touch->target_id,&current)!=0||
				current.generation!=touch->target_info.generation||
				current.frame!=touch->target_info.frame||
				current.config.x!=touch->target_info.config.x||
				current.config.y!=touch->target_info.config.y||
				current.config.width!=touch->target_info.config.width||
				current.config.height!=touch->target_info.config.height||
				!current.config.visible){
				window_seat_gesture_reset_locked(seat,batch);
				goto gesture_targets_done;
			}
		}
	}
	}
	gesture_targets_done:
	if(
		seat->keyboard_focus_valid&&
		(desktop_changed||window_seat_window_info_locked(seat,seat->keyboard_focus_id,&info)!=0)
	)window_seat_focus_locked(seat,NULL,source,input,batch);
	else if(seat->keyboard_focus_valid)seat->keyboard_focus_info=info;
	if(seat->ime.overlay&&
		(desktop_changed||window_seat_visible_info_locked(seat,seat->ime.overlay,&info)!=0))
		seat->ime=(window_seat_ime){0};
	if(seat->compositor->modal&&!seat->keyboard_focus_valid&&
		!window_seat_window_info_locked(seat,seat->compositor->modal->id,&info))
		window_seat_focus_locked(seat,&info,source,input,batch);
	if(
		seat->pointer_grab_valid&&
		(desktop_changed||window_seat_window_info_locked(seat,seat->pointer_grab_id,&info)!=0)
	)window_seat_pointer_cancel_locked(seat,source,input,batch);
	else if(seat->pointer_grab_valid)seat->pointer_grab_info=info;
	if(
		seat->pointer_focus_valid&&
		(desktop_changed||window_seat_window_info_locked(seat,seat->pointer_focus_id,&info)!=0)
	)window_seat_pointer_leave_locked(seat,source,input,batch);
	else if(seat->pointer_focus_valid)seat->pointer_focus_info=info;
	for(size_t source_index=0;source_index<seat->source_capacity;source_index++){
		window_seat_source*current=&seat->sources[source_index];
		if(!current->used)continue;
		for(unsigned slot=0;slot<ARRAY_SIZE(current->touches);slot++){
			window_seat_touch*touch=&current->touches[slot];
			if(desktop_changed){
					if(window_seat_gesture_slot_owned_locked(seat,current,slot))
					window_seat_gesture_reset_locked(seat,batch);
				window_seat_cancel_touch_locked(seat,current,slot,input,batch);
				touch->active=false;
				touch->down_pending=false;
				touch->up_pending=false;
				continue;
			}
			if(!touch->delivered){
					if(window_seat_gesture_slot_owned_locked(seat,current,slot)&&
					window_seat_window_info_locked(seat,touch->target_id,&info)!=0)
					window_seat_gesture_reset_locked(seat,batch);
				continue;
			}
			if(window_seat_window_info_locked(seat,touch->target_id,&info)!=0){
				window_seat_cancel_touch_locked(seat,current,slot,input,batch);
				touch->active=false;
				touch->down_pending=false;
				touch->up_pending=false;
			}else touch->target_info=info;
		}
	}
	window_seat_validate_stylus_locked(seat,desktop_changed,input,batch);
}

void window_seat_pointer_update_locked(
	window_seat*seat,int64_t x,int64_t y,
	input_dev*source,const input_event_data*input,
	bool motion,window_seat_batch*batch
){
	window_hit_info hit;
	window_info*target=NULL;
	window_seat_event event;
	uint32_t region=0;
	seat->pointer_x=x,seat->pointer_y=y;
	if(seat->pointer_grab_valid&&
		!window_output_pixel_allowed(seat->compositor->display,x,y)){
		window_seat_pointer_cancel_locked(seat,source,input,batch);
		window_seat_pointer_leave_locked(seat,source,input,batch);
	}
	if(seat->pointer_grab_valid){
		target=&seat->pointer_grab_info;
		region=seat->pointer_grab_region;
	}else if(window_hit_test_locked(seat->compositor,x,y,NULL,&hit)==0){
		target=&hit.window;
		region=hit.region;
	}
	if(
		seat->pointer_focus_valid&&
		(!target||seat->pointer_focus_id!=target->config.id)
	)window_seat_pointer_leave_locked(seat,source,input,batch);
	if(target&&(!seat->pointer_focus_valid||seat->pointer_focus_id!=target->config.id)){
		seat->pointer_focus_info=*target;
		seat->pointer_focus_id=target->config.id;
		seat->pointer_focus_region=region;
		seat->pointer_focus_valid=true;
		event=window_seat_event_create(seat,WINDOW_SEAT_EVENT_POINTER_ENTER,source,input);
		window_seat_fill_target(&event,target,x,y,region);
		(void)window_seat_batch_add(batch,&event);
	}else if(target)seat->pointer_focus_info=*target,seat->pointer_focus_region=region;
	if(motion){
		event=window_seat_event_create(seat,WINDOW_SEAT_EVENT_POINTER_MOTION,source,input);
		if(target)window_seat_fill_target(&event,target,x,y,region);
		(void)window_seat_batch_add(batch,&event);
	}
}

int window_seat_create(
	window_compositor*compositor,window_seat_event_fn event,
	void*data,window_seat**result
){
	window_seat*seat;
	uintn_t flags;
	int r=0;
	if(result)*result=NULL;
	if(unlikely(!compositor||!event||!result))RET(EINVAL);
	if(unlikely(!(seat=zalloc(sizeof(*seat)))))RET(ENOMEM);
	seat->source_capacity=WINDOW_SEAT_INITIAL_INPUTS;
	seat->sources=zalloc(seat->source_capacity*sizeof(*seat->sources));
	if(unlikely(!seat->sources)){
		free(seat);
		RET(ENOMEM);
	}
	seat->compositor=compositor;
	seat->event=event;
	seat->data=data;
	seat->attach_generation=__atomic_add_fetch(
		&window_seat_next_attach_generation,1,__ATOMIC_ACQ_REL
	);
	if(!seat->attach_generation)seat->attach_generation=1;
	seat->input_revision=1;
	seat->gesture_timer=ktimer_initiator(window_seat_gesture_timer_fn);
	seat->keyboard_focus_id=WINDOW_SEAT_TARGET_NONE;
	seat->pointer_focus_id=WINDOW_SEAT_TARGET_NONE;
	seat->pointer_grab_id=WINDOW_SEAT_TARGET_NONE;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered))r=ENODEV;
	else if(compositor->seat)r=EEXIST;
	else{
		seat->desktop=compositor->active_desktop;
		seat->registered=true;
		compositor->seat=seat;
		*result=seat;
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(r){
		free(seat->sources);
		free(seat);
	}
	return r;
}

int window_seat_destroy(window_seat*seat){
	window_compositor*compositor=seat?seat->compositor:NULL;
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)))r=ENODEV;
	else if(seat->dispatching||seat->event_count)r=EBUSY;
	else{
		seat->stopping=true;
		compositor->seat=NULL;
		seat->registered=false;
		seat->stopping=true;
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(!r){
		ktimer_cancel(&seat->gesture_timer);
		free(seat->sources);
		free(seat);
	}
	return r;
}

static bool window_seat_device_has_touch(input_dev*device){
	return device&&(device->kind==INPUT_DEVICE_TOUCHSCREEN||
		(device->properties&INPUT_PROP_DIRECT));
}

static bool window_seat_device_has_stylus(input_dev*device){
	return device&&(input_test_capability(device,EV_KEY,BTN_TOOL_PEN)||
		input_test_capability(device,EV_KEY,BTN_TOOL_RUBBER)||
		input_test_capability(device,EV_KEY,BTN_STYLUS));
}

static bool window_seat_has_capability(
	window_seat*seat,unsigned output_index,
	bool(*matches)(input_dev*device)
){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_device*first;
	unsigned default_index=UINT_MAX;
	uintn_t flags;
	bool found=false;
	if(!compositor)return false;
	if((first=window_device_acquire_first_output())){
		default_index=first->index;
		window_device_release_output(first);
	}
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(window_seat_valid_locked(seat))
		for(size_t index=0;index<seat->source_capacity;index++)
			if(seat->sources[index].used&&
				matches(seat->sources[index].device)&&
				window_input_device_targets_output(
					seat->sources[index].device,output_index,default_index
				)){
				found=true;
				break;
			}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return found;
}

bool window_seat_has_touch(window_seat*seat,unsigned output_index){
	return window_seat_has_capability(
		seat,output_index,window_seat_device_has_touch
	);
}

bool window_seat_has_stylus(window_seat*seat,unsigned output_index){
	return window_seat_has_capability(
		seat,output_index,window_seat_device_has_stylus
	);
}

int window_seat_get_state(window_seat*seat,window_seat_state*state){
	window_compositor*compositor=seat?seat->compositor:NULL;
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor||!state))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)))r=ENODEV;
	else *state=(window_seat_state){
		.pointer_x=seat->pointer_x,
		.pointer_y=seat->pointer_y,
		.focus_serial=seat->focus_generation,
		.keyboard_focus_id=seat->keyboard_focus_id,
		.pointer_focus_id=seat->pointer_focus_id,
		.pointer_grab_id=seat->pointer_grab_id,
		.pointer_button_count=seat->pointer_button_count,
		.active_touches=seat->active_touches,
		.input_count=seat->input_count,
		.pointer_placed=seat->pointer_placed,
		.pointer_visible=seat->pointer_visible,
	};
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
}

bool window_seat_keyboard_focused(window_seat*seat,window*win){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_info info;
	uintn_t flags;
	bool focused;
	if(unlikely(!compositor||!win))return false;
	flags=spinlock_lock_irqsave(&compositor->lock);
	/* Focus may trail a window just hidden or covered, so the window is looked at too. */
	focused=window_seat_valid_locked(seat)&&!seat->stopping&&window_valid_locked(win,compositor)&&
		seat->keyboard_focus_valid&&seat->keyboard_focus_id==win->id&&
		!window_seat_window_info_locked(seat,win->id,&info)&&
		!info.config.keyboard_focus_ignore&&!info.config.input_ignore;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return focused;
}

int window_seat_refresh_locked(window_seat*seat,window_seat_batch*batch){
	if(unlikely(!window_seat_valid_locked(seat)||!batch||batch->seat!=seat))return ENODEV;
	if(unlikely(seat->stopping))return ENODEV;
	window_seat_gesture_expire_locked(seat,batch);
	window_seat_validate_targets_locked(seat,NULL,NULL,batch);
	if(!seat->pointer_placed)return batch->overflow?EOVERFLOW:0;
	window_seat_pointer_update_locked(
		seat,seat->pointer_x,seat->pointer_y,NULL,NULL,false,batch
	);
	return batch->overflow?EOVERFLOW:0;
}

int window_seat_refresh(window_seat*seat){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	uintn_t flags;
	int r;
	if(unlikely(!compositor))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	r=window_seat_refresh_locked(seat,&batch);
	window_seat_batch_arm_locked(seat,&batch);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
	return r;
}

int window_seat_set_keyboard_focus(window_seat*seat,window*win){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	window_info info;
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else{
		window_seat_validate_targets_locked(seat,NULL,NULL,&batch);
		if(win){
			if(!window_valid_locked(win,compositor)||window_seat_window_info_locked(seat,win->id,&info)!=0)r=ENOENT;
			else window_seat_focus_locked(seat,&info,NULL,NULL,&batch);
		}else window_seat_focus_locked(seat,NULL,NULL,NULL,&batch);
	}
	window_seat_batch_arm_locked(seat,&batch);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
	if(!r&&batch.overflow)r=EOVERFLOW;
	return r;
}

int window_seat_clear_keyboard_focus(window_seat*seat){
	return window_seat_set_keyboard_focus(seat,NULL);
}

/* The highest window that takes keys, other than except; a modal one is the only candidate. */
static bool window_seat_next_focus_locked(window_seat*seat,const window*except,window_info*next){
	window_compositor*compositor=seat->compositor;
	window_info info;
	bool found=false;
	for(window*win=compositor->windows;win;win=win->next){
		if(win==except||window_seat_window_info_locked(seat,win->id,&info)!=0||
			info.config.keyboard_focus_ignore||info.config.input_ignore)continue;
		if(!found||info.z>next->z)*next=info,found=true;
	}
	return found;
}

/* Takes no focus when keys become welcome; a focused window that stops taking them hands focus on. */
int window_seat_set_keyboard_focusable(window_seat*seat,window*win,bool focusable,bool*changed){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	window_info next;
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor||!changed))RET(EINVAL);
	*changed=false;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else if(!window_valid_locked(win,compositor))r=ENOENT;
	else if(win->keyboard_focus_ignore==focusable){
		win->keyboard_focus_ignore=!focusable;
		*changed=true;
		if(!focusable&&seat->keyboard_focus_valid&&seat->keyboard_focus_id==win->id)
			window_seat_focus_locked(
				seat,window_seat_next_focus_locked(seat,win,&next)?&next:NULL,NULL,NULL,&batch
			);
		window_seat_validate_targets_locked(seat,NULL,NULL,&batch);
	}
	window_seat_batch_arm_locked(seat,&batch);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
	if(!r&&batch.overflow)r=EOVERFLOW;
	return r;
}

/*
 * Takes the touches now on win away from it: each gets TOUCH_CANCEL, and the
 * rest of it goes nowhere until the finger lifts. The manager does this to a
 * swipe it recognises as its own, such as a Back swipe in from an edge.
 */
int window_seat_cancel_touches(window_seat*seat,window*win){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor||!win))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else if(!window_valid_locked(win,compositor))r=ENOENT;
	else for(size_t source_index=0;source_index<seat->source_capacity;source_index++){
		window_seat_source*current=&seat->sources[source_index];
		if(!current->used)continue;
		for(unsigned slot=0;slot<ARRAY_SIZE(current->touches);slot++){
			window_seat_touch*touch=&current->touches[slot];
			if(touch->delivered&&touch->target_id==win->id)
				window_seat_cancel_touch_locked(seat,current,slot,NULL,&batch);
		}
	}
	window_seat_batch_arm_locked(seat,&batch);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
	if(!r&&batch.overflow)r=EOVERFLOW;
	return r;
}

int window_seat_inject_key(window_seat*seat,uint32_t keycode,bool pressed){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	input_event_data input={
		.type=EV_KEY,
		.code=(uint16_t)keycode,
		.value=pressed?1:0,
		.synthetic=true,
	};
	window_seat_event event;
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor||keycode>UINT16_MAX))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else if(!seat->keyboard_focus_valid)r=ENOENT;
	else{
		event=window_seat_event_create(seat,WINDOW_SEAT_EVENT_KEYBOARD_KEY,NULL,&input);
		window_seat_fill_target(
			&event,&seat->keyboard_focus_info,seat->pointer_x,seat->pointer_y,0
		);
		if(!window_seat_batch_add(&batch,&event))r=EOVERFLOW;
	}
	window_seat_batch_arm_locked(seat,&batch);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
	if(!r&&batch.overflow)r=EOVERFLOW;
	return r;
}

int window_seat_inject_device_input(
	window_seat*seat,window*target,const input_event_data*input,
	uint32_t source_kind, const input_id *source_id, bool allow_unfocused
){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	window_seat_event event;
	window_info target_info;
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor||!target||!input||!source_id))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else if(!window_valid_locked(target,compositor))r=ENOENT;
	else if (
		(!seat->keyboard_focus_valid && !allow_unfocused) ||
		(seat->keyboard_focus_valid && seat->keyboard_focus_id != target->id)
	) {
		r = EACCES;
	}
	else if((r=window_seat_window_info_locked(seat,target->id,&target_info))==0){
		input_event_data injected=*input;
		injected.synthetic=true;
		event=window_seat_event_create(
			seat,WINDOW_SEAT_EVENT_DEVICE_INPUT,NULL,&injected
		);
		event.input.synthetic=true;
		event.source_id=*source_id;
		event.source_kind=source_kind;
		event.has_source=true;
		event.target_only=true;
		window_seat_fill_target(
			&event,&target_info,seat->pointer_x,seat->pointer_y,0
		);
		if(!window_seat_batch_add(&batch,&event))r=EOVERFLOW;
	}
	window_seat_batch_arm_locked(seat,&batch);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
	if(!r&&batch.overflow)r=EOVERFLOW;
	return r;
}

int window_seat_inject_pointer_input(
	window_seat*seat,window*target,const input_event_data*input
){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_info info;
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor||!target||!input||(
		input->type!=EV_REL&&input->type!=EV_KEY&&input->type!=EV_SYN
	)))RET(EINVAL);
	if(input->type==EV_REL&&input->code!=REL_X&&input->code!=REL_Y&&
		input->code!=REL_WHEEL&&input->code!=REL_HWHEEL&&
		input->code!=REL_WHEEL_HI_RES&&input->code!=REL_HWHEEL_HI_RES)RET(EINVAL);
	if(input->type==EV_KEY&&(
		input->code<BTN_LEFT||input->code>BTN_TASK||
		(input->value!=0&&input->value!=1)
	))RET(EINVAL);
	if(input->type==EV_SYN&&(
		(input->code!=SYN_REPORT&&input->code!=SYN_DROPPED)||input->value
	))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else if(!window_valid_locked(target,compositor))r=ENOENT;
	else if(!seat->keyboard_focus_valid||seat->keyboard_focus_id!=target->id)r=EACCES;
	else if(window_seat_window_info_locked(seat,target->id,&info)!=0)r=EACCES;
	else if(!seat->injected_pointer_ready){
		memzero(&seat->injected_pointer,sizeof(seat->injected_pointer));
		seat->injected_pointer.name="window-seat-touchpad";
		seat->injected_pointer.kind=INPUT_DEVICE_TOUCHPAD;
		seat->injected_pointer.properties=INPUT_PROP_POINTER;
		seat->injected_pointer.id=(input_id){
			.bustype=BUS_VIRTUAL,.vendor=0x4155,.product=0x5450,.version=1,
		};
		(void)input_set_capability(&seat->injected_pointer,EV_REL,REL_X);
		(void)input_set_capability(&seat->injected_pointer,EV_REL,REL_Y);
		(void)input_set_capability(&seat->injected_pointer,EV_REL,REL_WHEEL);
		(void)input_set_capability(&seat->injected_pointer,EV_REL,REL_HWHEEL);
		(void)input_set_capability(&seat->injected_pointer,EV_REL,REL_WHEEL_HI_RES);
		(void)input_set_capability(&seat->injected_pointer,EV_REL,REL_HWHEEL_HI_RES);
		(void)input_set_capability(&seat->injected_pointer,EV_KEY,BTN_LEFT);
		seat->injected_pointer_ready=true;
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(r)return r;
	return window_seat_route_input(seat,&seat->injected_pointer,input);
}

int window_seat_inject_key_to_window(
	window_seat*seat,window*target,uint32_t keycode,bool pressed
){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	window_info info;
	input_event_data input={
		.type=EV_KEY,
		.code=(uint16_t)keycode,
		.value=pressed?1:0,
		.synthetic=true,
	};
	window_seat_event event;
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor||!target||keycode>UINT16_MAX))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else if(!window_valid_locked(target,compositor)||
		window_seat_window_info_locked(seat,target->id,&info)!=0)r=ENOENT;
	else{
		event=window_seat_event_create(seat,WINDOW_SEAT_EVENT_KEYBOARD_KEY,NULL,&input);
		window_seat_fill_target(&event,&info,seat->pointer_x,seat->pointer_y,0);
		if(!window_seat_batch_add(&batch,&event))r=EOVERFLOW;
	}
	window_seat_batch_arm_locked(seat,&batch);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
	if(!r&&batch.overflow)r=EOVERFLOW;
	return r;
}

int window_seat_route_pointer_position(
	window_seat*seat,int64_t x,int64_t y,input_dev*source,
	const input_event_data*input,bool motion
){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	screen_info info;
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor||x<0||y<0))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else if(unlikely(compositor->updating||compositor->committing))r=EBUSY;
	else{
		{
			r=window_output_logical_info(compositor->display,&info);
			if(!r){
				if(!info.width||!info.height)r=ENODEV;
				else{
					window_seat_validate_targets_locked(seat,source,input,&batch);
					x=MIN(x,(int64_t)MIN(info.width-1,(size_t)INT64_MAX));
					y=MIN(y,(int64_t)MIN(info.height-1,(size_t)INT64_MAX));
					seat->pointer_placed=true;
					/* A device moved it; a position set by the manager keeps the cursor as it was. */
					if(source)seat->pointer_visible=true;
					window_seat_pointer_update_locked(seat,x,y,source,input,motion,&batch);
				}
			}
		}
	}
	window_seat_batch_arm_locked(seat,&batch);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
	if(!r&&batch.overflow)r=EOVERFLOW;
	return r;
}

int window_seat_set_pointer_position(window_seat*seat,int64_t x,int64_t y){
	return window_seat_route_pointer_position(seat,x,y,NULL,NULL,true);
}
