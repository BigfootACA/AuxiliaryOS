/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux input-event translation and routing for kernel window seats.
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
#include<kernel/core/log.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/input/input.h>
#include<kernel/interaction/input/input-stream.h>
#include<kernel/time/timer.h>
#include<kernel/video/screen.h>
#include<kernel/video/seat.h>
#include<sys/window.h>
#include"window-private.h"
#include"seat-private.h"
#include"device-private.h"


static int64_t window_seat_add_saturated(int64_t value,int64_t increment){
	if(increment>0&&value>INT64_MAX-increment)return INT64_MAX;
	if(increment<0&&value<INT64_MIN-increment)return INT64_MIN;
	return value+increment;
}

void window_seat_axis_accumulate(
	window_seat_axis*axis,const input_event_data*input
){
	bool high_resolution;
	if(unlikely(!axis||!input||!input->value))return;
	if(input->code!=REL_WHEEL&&input->code!=REL_HWHEEL&&
		input->code!=REL_WHEEL_HI_RES&&input->code!=REL_HWHEEL_HI_RES)return;
	high_resolution=input->code==REL_WHEEL_HI_RES||input->code==REL_HWHEEL_HI_RES;
	if(high_resolution){
		axis->high_resolution=window_seat_add_saturated(axis->high_resolution,input->value);
		axis->high_resolution_change=*input;
		axis->high_resolution_seen=true;
	}else{
		axis->legacy=window_seat_add_saturated(axis->legacy,input->value);
		axis->legacy_change=*input;
		axis->legacy_seen=true;
	}
}

bool window_seat_axis_resolve(
	const window_seat_axis*axis,int64_t*value,input_event_data*change
){
	if(unlikely(!axis||!value||!change))return false;
	if(axis->high_resolution_seen){
		*value=axis->high_resolution;
		*change=axis->high_resolution_change;
		return *value!=0;
	}
	if(axis->legacy_seen){
		*value=axis->legacy;
		*change=axis->legacy_change;
		return *value!=0;
	}
	*value=0;
	memzero(change,sizeof(*change));
	return false;
}

void window_seat_axis_reset(window_seat_axis*axis){
	if(axis)memzero(axis,sizeof(*axis));
}

static int window_seat_output_info(window_seat*seat,screen_info*info,uint32_t*rotation){
	display_geometry_snapshot snapshot;
	int r;
	if(unlikely(!seat||!seat->compositor||!info))RET(ENODEV);
	r=display_get_geometry_snapshot(seat->compositor->display,&snapshot);
	if(r)return r;
	*info=snapshot.scanout;
	info->width=snapshot.logical_width,info->height=snapshot.logical_height;
	if(rotation)*rotation=snapshot.rotation;
	return 0;
}

/* A scanout point as the logical output shows it; width and height are logical. */
static void window_seat_logical_point(
	uint32_t rotation,size_t width,size_t height,int64_t sx,int64_t sy,int64_t*x,int64_t*y
){
	switch(rotation){
	case 90:*x=sy,*y=(int64_t)height-1-sx;break;
	case 180:*x=(int64_t)width-1-sx,*y=(int64_t)height-1-sy;break;
	case 270:*x=(int64_t)width-1-sy,*y=sx;break;
	default:*x=sx,*y=sy;break;
	}
}

static void window_seat_scanout_point(
	uint32_t rotation,size_t width,size_t height,int64_t x,int64_t y,int64_t*sx,int64_t*sy
){
	switch(rotation){
	case 90:*sx=(int64_t)height-1-y,*sy=x;break;
	case 180:*sx=(int64_t)width-1-x,*sy=(int64_t)height-1-y;break;
	case 270:*sx=y,*sy=(int64_t)width-1-x;break;
	default:*sx=x,*sy=y;break;
	}
}

static int window_seat_gesture_contact_index_locked(
	const window_seat*seat,const window_seat_source*source,unsigned slot,
	bool create
);

static bool window_seat_gesture_slot_locked(
	const window_seat*seat,const window_seat_source*source,unsigned slot
){
	int index;
	const window_seat_touch*touch;
	if(!seat||!source||!seat->gesture.active||slot>=32U)return false;
	index=window_seat_gesture_contact_index_locked(seat,source,slot,false);
	if(index<0||!(seat->gesture.slots&BIT(index)))return false;
	touch=&source->touches[slot];
	return touch->contact_generation==seat->gesture.contact_generation[index];
}

static int window_seat_gesture_contact_index_locked(
	const window_seat*seat,const window_seat_source*source,unsigned slot,
	bool create
){
	int free_index=-1;
	if(!seat||!source||slot>=ARRAY_SIZE(source->touches))return -1;
	for(unsigned index=0;index<ARRAY_SIZE(seat->gesture.contact_source);index++){
		if(seat->gesture.contact_source[index]==source&&
			seat->gesture.contact_slot[index]==slot)
			return (int)index;
		if(free_index<0&&!(seat->gesture.slots&BIT(index)))
			free_index=(int)index;
	}
	return create?free_index:-1;
}

static bool window_seat_gesture_source_locked(
	const window_seat*seat,const window_seat_source*source
){
	if(!seat||!source)return false;
	for(unsigned index=0;index<ARRAY_SIZE(seat->gesture.contact_source);index++)
		if((seat->gesture.slots&BIT(index))&&
			seat->gesture.contact_source[index]==source)return true;
	return false;
}

static window_seat_source*window_seat_gesture_source_for_device_locked(
	window_seat*seat,input_dev*device
){
	if(!seat||!device)return NULL;
	for(size_t index=0;index<seat->source_capacity;index++){
		window_seat_source*source=&seat->sources[index];
		if(source->used&&source->device==device)return source;
	}
	return NULL;
}

static void window_seat_gesture_remove_slot_locked(
	window_seat*seat,const window_seat_source*source,unsigned slot
){
	int index=window_seat_gesture_contact_index_locked(seat,source,slot,false);
	if(index<0)return;
	seat->gesture.slots&=~BIT(index);
	seat->gesture.contact_source[index]=NULL;
	seat->gesture.contact_slot[index]=0;
	seat->gesture.contact_generation[index]=0;
}

static bool window_seat_gesture_owner_equal(
	const window_seat_gesture_owner*left,const window_seat_gesture_owner*right
){
	return left&&right&&left->identity==right->identity&&
		left->generation==right->generation;
}

static bool window_seat_gesture_region_locked(
	const window_seat*seat,int64_t x,int64_t y
){
	if(!seat)return false;
	for(size_t index=0;index<seat->gesture.region_count;index++){
		const window_seat_gesture_region*region=&seat->gesture.regions[index];
		if(x<region->x||y<region->y||
			(uint64_t)x-(uint64_t)region->x>=region->width||
			(uint64_t)y-(uint64_t)region->y>=region->height)continue;
		return true;
	}
	return false;
}

static void window_seat_gesture_notice_locked(
	window_seat*seat,window_seat_source*source,window_seat_touch*touch,
	const window_seat_event*input,uint32_t kind,window_seat_batch*batch
){
	window_seat_event event;
	if(unlikely(!seat||!batch||!seat->gesture.active))return;
	event=window_seat_event_create(
		seat,WINDOW_SEAT_EVENT_GESTURE,source?source->device:NULL,
		touch?&touch->change:NULL
	);
	event.gesture=seat->gesture.stream;
	event.gesture_generation=seat->gesture.stream_owner.generation;
	event.gesture_revision=seat->gesture.generation;
	event.gesture_owner=seat->gesture.stream_owner.identity;
	event.gesture_source=source?source->device:NULL;
	event.gesture_kind=kind;
	if(input){
		switch(input->type){
		case WINDOW_SEAT_EVENT_TOUCH_DOWN:
			event.gesture_contact_type=WINDOW_GESTURE_CONTACT_DOWN;
		break;
		case WINDOW_SEAT_EVENT_TOUCH_MOTION:
			event.gesture_contact_type=WINDOW_GESTURE_CONTACT_MOTION;
		break;
		case WINDOW_SEAT_EVENT_TOUCH_UP:
			event.gesture_contact_type=WINDOW_GESTURE_CONTACT_UP;
		break;
		case WINDOW_SEAT_EVENT_TOUCH_CANCEL:
			event.gesture_contact_type=WINDOW_GESTURE_CONTACT_CANCEL;
		break;
		default:break;
		}
	}
	if(touch){
		event.slot=(uint32_t)(touch-source->touches);
		event.contact_generation=touch->contact_generation;
		window_seat_fill_target(
			&event,&touch->target_info,
			touch->x_valid?touch->global_x:seat->pointer_x,
			touch->y_valid?touch->global_y:seat->pointer_y,touch->region
		);
	}
	if(kind==WINDOW_SEAT_GESTURE_RESET&&
		seat->event_count>=ARRAY_SIZE(seat->events)){
		/* RESET is a terminal fence; make room for it rather than dropping it. */
		seat->event_tail=(seat->event_tail+1U)%ARRAY_SIZE(seat->events);
		seat->event_count--;
		batch->overflow=true;
	}
	(void)window_seat_batch_add(batch,&event);
}

static void window_seat_gesture_clear_locked(window_seat*seat){
	if(!seat)return;
	ktimer_disarm(&seat->gesture_timer);
	seat->gesture.source=NULL;
	memzero(seat->gesture.contact_source,sizeof(seat->gesture.contact_source));
	memzero(seat->gesture.contact_slot,sizeof(seat->gesture.contact_slot));
	memzero(seat->gesture.contact_generation,sizeof(seat->gesture.contact_generation));
	memzero(&seat->gesture.stream_owner,sizeof(seat->gesture.stream_owner));
	seat->gesture.stream=0;
	seat->gesture.slots=0;
	seat->gesture.delivered_slots=0;
	seat->gesture.prefix_count=0;
	seat->gesture.active=false;
	seat->gesture.claimed=false;
	seat->gesture.provisional=false;
	seat->gesture.deadline_ms=0;
	seat->gesture.claimed_deadline_ms=0;
}

static window_seat_touch*window_seat_gesture_touch_locked(
	window_seat*seat,window_seat_source*source,unsigned slot
);

static void window_seat_gesture_cancel_prefix_locked(
	window_seat*seat,window_seat_batch*batch
){
	window_seat_event event;
	if(!seat||!batch||!seat->gesture.active||!seat->gesture.provisional)return;
	for(unsigned index=0;index<seat->gesture.prefix_count;index++){
		const window_seat_event*down=&seat->gesture.prefix[index];
		window_seat_source*source;
		window_seat_touch*touch;
		if(down->type!=WINDOW_SEAT_EVENT_TOUCH_DOWN)continue;
		source=window_seat_gesture_source_for_device_locked(
			seat,down->gesture_source?:seat->gesture.source->device
		);
		if(!source)continue;
		event=window_seat_event_create(
			seat,WINDOW_SEAT_EVENT_TOUCH_CANCEL,
			source->device,&down->input
		);
		event.gesture=seat->gesture.stream;
		event.gesture_generation=seat->gesture.stream_owner.generation;
		event.gesture_revision=seat->gesture.generation;
		event.gesture_owner=seat->gesture.stream_owner.identity;
		event.gesture_source=source->device;
		event.gesture_target=true;
		event.slot=down->slot;
		if(down->has_target)window_seat_fill_target(
			&event,&down->target,down->global_x,down->global_y,down->region
		);
		if(!window_seat_batch_add(batch,&event)){
			if(seat->gesture.source)
				seat->gesture.source->gesture_quarantine_slots|=seat->gesture.slots;
			break;
		}
		if(down->slot<32U&&(touch=window_seat_gesture_touch_locked(
			seat,source,down->slot))&&(touch->delivered||touch->terminal_pending)){
			touch->delivered=false;
			touch->terminal_pending=false;
			touch->delivered_gesture=0;
			touch->delivered_gesture_source=NULL;
			if(seat->active_touches)seat->active_touches--;
		}
	}
}

void window_seat_gesture_reset_locked(
	window_seat*seat,window_seat_batch*batch
){
	uint32_t slots;
	if(!seat||!seat->gesture.active)return;
	slots=seat->gesture.slots;
	for(unsigned index=0;index<ARRAY_SIZE(seat->gesture.contact_source);index++){
		window_seat_source*source=seat->gesture.contact_source[index];
		unsigned slot=seat->gesture.contact_slot[index];
		if(!(slots&BIT(index))||!source||slot>=32U)continue;
		if(batch&&batch->overflow)source->gesture_quarantine_slots|=BIT(slot);
	}
	window_seat_gesture_cancel_prefix_locked(seat,batch);
	window_seat_gesture_notice_locked(seat,seat->gesture.source,NULL,NULL,
		WINDOW_SEAT_GESTURE_RESET,batch);
	for(unsigned index=0;index<ARRAY_SIZE(seat->gesture.contact_source);index++){
		window_seat_source*source=seat->gesture.contact_source[index];
		unsigned slot=seat->gesture.contact_slot[index];
		if(!(slots&BIT(index))||!source||slot>=32U)continue;
		/* RESET only terminates this stream; other live contacts retain their
		 * replay and quarantine fences until their own terminal event. */
		source->gesture_replay_slots&=~BIT(slot);
		if(!batch||!batch->overflow)
			source->gesture_quarantine_slots&=~BIT(slot);
	}
	window_seat_gesture_clear_locked(seat);
}

static uint64_t window_seat_gesture_now(const window_seat*seat){
#ifdef CONFIG_FULL_SELFTEST
	if(seat->gesture_test_clock_ms)return seat->gesture_test_clock_ms;
#endif
	(void)seat;
	return timer_read_milliseconds();
}

static void window_seat_gesture_arm(window_seat*seat,uint64_t deadline){
#ifdef CONFIG_FULL_SELFTEST
	if(seat->gesture_test_clock_ms)return;
#endif
	ktimer_arm(&seat->gesture_timer,deadline);
}

static bool window_seat_gesture_append_locked(
	window_seat*seat,window_seat_source*source,window_seat_touch*touch,
	const window_seat_event*input,uint32_t kind,window_seat_batch*batch
){
	unsigned slot;
	int index;
	if(unlikely(!seat||!source||!touch||!input||!batch||!seat->gesture.active))
		return false;
	slot=(unsigned)(touch-source->touches);
	if(kind==WINDOW_SEAT_GESTURE_BEGIN){
		seat->gesture.source=source;
		seat->gesture.stream=++seat->next_gesture;
		if(!seat->gesture.stream)seat->gesture.stream=++seat->next_gesture;
		seat->gesture.slots=0;
		seat->gesture.delivered_slots=0;
		seat->gesture.prefix_count=0;
		seat->gesture.claimed=false;
		seat->gesture.provisional=seat->gesture.provisional_mode;
		seat->gesture.stream_owner=seat->gesture.owner;
		seat->gesture.deadline_ms=window_seat_gesture_now(seat)+120U;
		seat->gesture.claimed_deadline_ms=0;
		window_seat_gesture_arm(seat,seat->gesture.deadline_ms);
	}
	index=window_seat_gesture_contact_index_locked(seat,source,slot,true);
	if(index<0){
		window_seat_gesture_reset_locked(seat,batch);
		return false;
	}
	seat->gesture.contact_source[index]=source;
	seat->gesture.contact_slot[index]=slot;
	if(!seat->gesture.claimed){
		window_seat_event record=*input;
		if(seat->gesture.prefix_count>=ARRAY_SIZE(seat->gesture.prefix)){
			window_seat_gesture_reset_locked(seat,batch);
			return false;
		}
		record.gesture_source=source->device;
		seat->gesture.prefix[seat->gesture.prefix_count++]=record;
	}
	seat->gesture.slots|=BIT(index);
	seat->gesture.contact_generation[index]=touch->contact_generation;
	if(input->type==WINDOW_SEAT_EVENT_TOUCH_DOWN&&seat->gesture.provisional){
		window_seat_event delivered=*input;
		touch->delivered=true;
		touch->terminal_pending=true;
		touch->delivered_gesture=seat->gesture.stream;
		touch->delivered_gesture_source=source->device;
		seat->active_touches++;
		seat->gesture.delivered_slots|=BIT(index);
		delivered.gesture=seat->gesture.stream;
		delivered.gesture_generation=seat->gesture.stream_owner.generation;
		delivered.gesture_revision=seat->gesture.generation;
		delivered.gesture_owner=seat->gesture.stream_owner.identity;
		delivered.gesture_source=source->device;
		delivered.gesture_target=true;
		if(!window_seat_batch_add(batch,&delivered)){
			window_seat_gesture_reset_locked(seat,batch);
			return false;
		}
	}
	window_seat_gesture_notice_locked(seat,source,touch,input,kind,batch);
	if(batch->overflow){
		window_seat_gesture_reset_locked(seat,batch);
		return false;
	}
	return true;
}

static bool window_seat_gesture_start_locked(
	window_seat*seat,window_seat_source*source,window_seat_touch*touch,
	const window_seat_event*input,window_seat_batch*batch
){
	if(!seat||!source||!touch||!input||seat->gesture.active||
		!seat->gesture.region_count||!source->trusted_direct||
		touch->tool_type!=MT_TOOL_FINGER||
		!window_seat_gesture_region_locked(seat,input->global_x,input->global_y))
		return false;
	seat->gesture.active=true;
	seat->gesture.focus_generation=seat->focus_generation;
	seat->gesture.focus_id=seat->keyboard_focus_id;
	seat->gesture.locks=seat->locks;
	seat->gesture.target_frame=input->has_target?input->target.frame:0;
	seat->gesture.target_generation=input->has_target?input->target.generation:0;
	seat->gesture.target_id=input->has_target?input->target.config.id:WINDOW_SEAT_TARGET_NONE;
	if(input->has_target)seat->gesture.target_info=input->target;
	(void)window_seat_gesture_append_locked(
		seat,source,touch,input,WINDOW_SEAT_GESTURE_BEGIN,batch
	);
	return true;
}

/*
 * A panel point as the scanout pixel shown there: the plane may mirror the
 * scanout onto the panel. width and height are the scanout's, never logical.
 */
static void window_seat_unmirror_point(
	window_seat*seat,size_t width,size_t height,int64_t px,int64_t py,int64_t*sx,int64_t*sy
){
	bool mirror_x=false,mirror_y=false;
	if(seat&&seat->compositor)(void)display_get_scanout_mirror(seat->compositor->display,&mirror_x,&mirror_y);
	*sx=mirror_x?(int64_t)width-1-px:px;
	*sy=mirror_y?(int64_t)height-1-py:py;
}

static uint64_t window_seat_scale_axis(uint64_t delta,uint64_t range,uint64_t span){
	uint64_t quotient=0,remainder=0;
	if(!delta||!range||!span)return 0;
	for(unsigned bit=sizeof(delta)*CHAR_BIT;bit;bit--){
		uint64_t numerator=remainder*2U;
		quotient*=2U;
		if(delta&(UINT64_C(1)<<(bit-1U)))numerator+=span;
		quotient+=numerator/range;
		remainder=numerator%range;
	}
	return quotient;
}

int64_t window_seat_map_axis(input_dev*device,unsigned code,int value,size_t extent){
	input_absinfo*info=&device->absinfo[code];
	uint64_t delta,range,span;
	int64_t clamped=value;
	if(extent<=1)return 0;
	span=extent-1;
	if(info->minimum>=info->maximum)return MIN(MAX(clamped,0),(int64_t)span);
	clamped=MAX((int64_t)info->minimum,MIN((int64_t)info->maximum,clamped));
	delta=(uint64_t)(clamped-(int64_t)info->minimum);
	range=(uint64_t)((int64_t)info->maximum-(int64_t)info->minimum);
	return (int64_t)MIN(window_seat_scale_axis(delta,range,span),span);
}

static bool window_seat_source_is_pointer(const window_seat_source*source){
	input_dev*device=source->device;
	if(source->direct||device->kind==INPUT_DEVICE_GAMEPAD)return false;
	return device->kind==INPUT_DEVICE_MOUSE||device->kind==INPUT_DEVICE_TOUCHPAD||
		device->kind==INPUT_DEVICE_TABLET||(device->properties&INPUT_PROP_POINTER)||
		input_test_capability(device,EV_REL,REL_X)||input_test_capability(device,EV_REL,REL_Y)||
		input_test_capability(device,EV_REL,REL_WHEEL)||input_test_capability(device,EV_REL,REL_HWHEEL)||
		input_test_capability(device,EV_REL,REL_WHEEL_HI_RES)||input_test_capability(device,EV_REL,REL_HWHEEL_HI_RES)||
		input_test_capability(device,EV_ABS,ABS_X)||input_test_capability(device,EV_ABS,ABS_Y);
}

static bool window_seat_source_is_keyboard(const window_seat_source*source){
	input_dev*device=source->device;
	return device->kind==INPUT_DEVICE_KEYBOARD||device->kind==INPUT_DEVICE_BUTTONS||
		device->kind==INPUT_DEVICE_REMOTE_CONTROL||device->kind==INPUT_DEVICE_GAMEPAD||
		(device->kind==INPUT_DEVICE_GENERIC&&!source->direct&&!window_seat_source_is_pointer(source));
}

static bool window_seat_device_has_stylus(input_dev*device){
	return device&&(input_test_capability(device,EV_KEY,BTN_TOOL_PEN)||
		input_test_capability(device,EV_KEY,BTN_TOOL_RUBBER)||
		input_test_capability(device,EV_KEY,BTN_STYLUS));
}

static bool window_seat_stylus_active(const window_seat_source*source){
	return source&&(source->stylus_in_range||source->stylus_tip||
		source->stylus_barrel||source->stylus_down_pending||
		source->stylus_up_pending||source->stylus_cancel_pending);
}

static bool window_seat_stylus_contact(const window_seat_source*source){
	return source&&(!source->multitouch||
		source->touches[source->current_slot].tool_type!=MT_TOOL_FINGER);
}

static void window_seat_source_init(
	window_seat*seat,window_seat_source*source,input_dev*device
){
	memzero(source,sizeof(*source));
	source->device=device;
	source->source_instance=++seat->next_source_instance;
	if(!source->source_instance)
		source->source_instance=++seat->next_source_instance;
	source->source_generation=++seat->next_source_generation;
	if(!source->source_generation)
		source->source_generation=++seat->next_source_generation;
	source->direct=(device->properties&INPUT_PROP_DIRECT)||device->kind==INPUT_DEVICE_TOUCHSCREEN;
	source->stylus=window_seat_device_has_stylus(device);
	source->trusted_direct=(device->properties&INPUT_PROP_DIRECT)&&
		device->kind==INPUT_DEVICE_TOUCHSCREEN;
	source->multitouch=source->direct&&
		input_test_capability(device,EV_ABS,ABS_MT_SLOT)&&
		input_test_capability(device,EV_ABS,ABS_MT_POSITION_X)&&
		input_test_capability(device,EV_ABS,ABS_MT_POSITION_Y);
	source->touchpad_multitouch=!source->direct&&device->kind==INPUT_DEVICE_TOUCHPAD&&
		input_test_capability(device,EV_ABS,ABS_MT_SLOT)&&
		input_test_capability(device,EV_ABS,ABS_MT_TRACKING_ID)&&
		input_test_capability(device,EV_ABS,ABS_MT_POSITION_X)&&
		input_test_capability(device,EV_ABS,ABS_MT_POSITION_Y);
	source->used=true;
	if(source->touchpad_multitouch)window_seat_touchpad_reset(source);
	else for(unsigned slot=0;slot<ARRAY_SIZE(source->touches);slot++){
		source->touches[slot].tracking_id=-1;
		source->touches[slot].tool_type=MT_TOOL_FINGER;
		source->touches[slot].target_id=WINDOW_SEAT_TARGET_NONE;
	}
	source->gamepad=device->kind==INPUT_DEVICE_GAMEPAD;
	seat->input_count++;
}

static int window_seat_pointer_button_index(const window_seat_source*source,unsigned code){
	if(code>=BTN_LEFT&&code<=BTN_TASK)return (int)(code-BTN_LEFT);
	if(source->device->kind==INPUT_DEVICE_TABLET&&code==BTN_TOUCH)return (int)(BTN_TASK-BTN_LEFT+1U);
	if(source->device->kind==INPUT_DEVICE_TABLET&&code==BTN_STYLUS)return (int)(BTN_TASK-BTN_LEFT+2U);
	return -1;
}

static window_seat_source*window_seat_find_source_locked(window_seat*seat,input_dev*device,bool create){
	window_seat_source*available=NULL;
	for(size_t index=0;index<seat->source_capacity;index++){
		window_seat_source*source=&seat->sources[index];
		if(source->used&&source->device==device)return source;
		if(!source->used&&!available)available=source;
	}
	if(!create||!available)return NULL;
	window_seat_source_init(seat,available,device);
	return available;
}

static void window_seat_input_revision_locked(window_seat*seat){
	if(seat->input_revision>=INT64_MAX)seat->input_revision=1;
	else seat->input_revision++;
}

static void window_seat_remove_ime_source_locked(
	window_seat*seat,input_dev*device,input_ime_role role
){
	unsigned write=0;
	bool changed=false;
	for(unsigned index=0;index<seat->ime_source_count;index++){
		window_seat_ime_source*entry=&seat->ime_sources[index];
		if(entry->device==device&&entry->role==role){
			changed=true;
			continue;
		}
		if(write!=index)seat->ime_sources[write]=*entry;
		write++;
	}
	if(changed){
		memzero(&seat->ime_sources[write],
			(seat->ime_source_count-write)*sizeof(seat->ime_sources[0]));
		seat->ime_source_count=write;
		window_seat_input_revision_locked(seat);
	}
}

static void window_seat_insert_ime_source_locked(
	window_seat*seat,input_dev*device,uint64_t id,input_ime_role role
){
	unsigned index=seat->ime_source_count++;
	while(index&&(
		seat->ime_sources[index-1].id>id||
		(seat->ime_sources[index-1].id==id&&
		 seat->ime_sources[index-1].role>role))){
		seat->ime_sources[index]=seat->ime_sources[index-1];
		index--;
	}
	seat->ime_sources[index]=(window_seat_ime_source){
		.device=device,.id=id,.role=role,
	};
}

int window_seat_assign_input_role_locked(
	window_seat*seat,input_dev*device,input_ime_role role
){
	window_seat_source*source;
	input_record record;
	uint64_t id;
	if(unlikely(!seat||!device||role>=INPUT_IME_ROLE_COUNT))return EINVAL;
	if(!(source=window_seat_find_source_locked(seat,device,false)))return ENOENT;
	if(!(input_get_ime_roles(device)&INPUT_IME_ROLE_BIT(role)))return ENOTSUP;
	if(source->ime_roles&INPUT_IME_ROLE_BIT(role))return 0;
	if(seat->ime_source_count>=WINDOW_SEAT_INPUT_MODE_MAX)return ENOSPC;
	if(!device->endpoint||input_endpoint_record_get(device->endpoint,&record))return ENODEV;
	id=record.id;
	if(!id)return ENODEV;
	source->ime_roles|=INPUT_IME_ROLE_BIT(role);
	source->ime_id=id;
	window_seat_insert_ime_source_locked(seat,device,id,role);
	window_seat_input_revision_locked(seat);
	return 0;
}

int window_seat_unassign_input_role_locked(
	window_seat*seat,input_dev*device,input_ime_role role
){
	window_seat_source*source;
	if(unlikely(!seat||!device||role>=INPUT_IME_ROLE_COUNT))return EINVAL;
	if(!(source=window_seat_find_source_locked(seat,device,false)))return ENOENT;
	if(!(source->ime_roles&INPUT_IME_ROLE_BIT(role)))return 0;
	window_seat_remove_ime_source_locked(seat,device,role);
	source->ime_roles&=~INPUT_IME_ROLE_BIT(role);
	if(!source->ime_roles)source->ime_id=0;
	return 0;
}

int window_seat_assign_input_locked(window_seat*seat,input_dev*device){
	window_seat_source*source;
	uint32_t roles;
	unsigned missing=0;
	if(unlikely(!seat||!device))return EINVAL;
	roles=input_get_ime_roles(device);
	if(!roles)return 0;
	if(!(source=window_seat_find_source_locked(seat,device,false)))return ENOENT;
	for(input_ime_role role=0;role<INPUT_IME_ROLE_COUNT;role++)
		if((roles&INPUT_IME_ROLE_BIT(role))&&
			!(source->ime_roles&INPUT_IME_ROLE_BIT(role)))missing++;
	if(missing>WINDOW_SEAT_INPUT_MODE_MAX-seat->ime_source_count)return ENOSPC;
	for(input_ime_role role=0;role<INPUT_IME_ROLE_COUNT;role++)
		if(roles&INPUT_IME_ROLE_BIT(role)){
			int r=window_seat_assign_input_role_locked(seat,device,role);
			if(r)return r;
		}
	return 0;
}

int window_seat_unassign_input_locked(window_seat*seat,input_dev*device){
	window_seat_source*source;
	uint32_t roles;
	if(unlikely(!seat||!device))return EINVAL;
	if(!(source=window_seat_find_source_locked(seat,device,false)))return ENOENT;
	roles=source->ime_roles;
	for(input_ime_role role=0;role<INPUT_IME_ROLE_COUNT;role++)
		if(roles&INPUT_IME_ROLE_BIT(role))
			(void)window_seat_unassign_input_role_locked(seat,device,role);
	return 0;
}

int window_seat_assign_input_role(
	window_seat*seat,input_dev*device,input_ime_role role
){
	window_compositor*compositor=seat?seat->compositor:NULL;
	uintn_t flags;
	int r;
	if(unlikely(!compositor||!device))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else r=window_seat_assign_input_role_locked(seat,device,role);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
}

int window_seat_unassign_input_role(
	window_seat*seat,input_dev*device,input_ime_role role
){
	window_compositor*compositor=seat?seat->compositor:NULL;
	uintn_t flags;
	int r;
	if(unlikely(!compositor||!device))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else r=window_seat_unassign_input_role_locked(seat,device,role);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
}

int window_seat_assign_input(window_seat*seat,input_dev*device){
	window_compositor*compositor=seat?seat->compositor:NULL;
	uintn_t flags;
	int r;
	if(unlikely(!compositor||!device))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else r=window_seat_assign_input_locked(seat,device);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
}

int window_seat_unassign_input(window_seat*seat,input_dev*device){
	window_compositor*compositor=seat?seat->compositor:NULL;
	uintn_t flags;
	int r;
	if(unlikely(!compositor||!device))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else r=window_seat_unassign_input_locked(seat,device);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
}

int window_seat_get_input_modes(window_seat*seat,window_seat_input_modes*modes){
	window_compositor*compositor=seat?seat->compositor:NULL;
	uintn_t flags;
	if(unlikely(!compositor||!modes))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat))){
		spinlock_unlock_irqrestore(&compositor->lock,flags);
		RET(ENODEV);
	}
	memzero(modes,sizeof(*modes));
	modes->attach_generation=seat->attach_generation;
	modes->input_revision=seat->input_revision;
	modes->seat=seat->seat_id;
	modes->count=seat->ime_source_count;
	for(unsigned index=0;index<seat->ime_source_count;index++)
		modes->sources[index]=(window_seat_input_mode){
			.id=seat->ime_sources[index].id,
			.role=seat->ime_sources[index].role,
		};
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return 0;
}

int window_seat_add_input(window_seat*seat,input_dev*device){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_source*replacement=NULL,*retired=NULL;
	window_seat_batch batch={.seat=seat};
	size_t replacement_capacity=0;
	uintn_t flags;
	int r;
	if(unlikely(!compositor||!device))RET(EINVAL);
	for(;;){
		flags=spinlock_lock_irqsave(&compositor->lock);
		if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
		else if(window_seat_find_source_locked(seat,device,false))r=0;
		else if(seat->input_count<seat->source_capacity){
			r=window_seat_find_source_locked(seat,device,true)?0:EFAULT;
		}else if(unlikely(seat->input_count==UINT_MAX))r=EOVERFLOW;
		else if(replacement&&replacement_capacity>seat->source_capacity){
			if(seat->gesture.active)
				window_seat_gesture_reset_locked(seat,&batch);
			memcpy(replacement,seat->sources,seat->source_capacity*sizeof(*replacement));
			retired=seat->sources;
			seat->sources=replacement;
			seat->source_capacity=replacement_capacity;
			replacement=NULL;
			r=window_seat_find_source_locked(seat,device,true)?0:EFAULT;
			window_seat_batch_arm_locked(seat,&batch);
		}else r=EAGAIN;
		spinlock_unlock_irqrestore(&compositor->lock,flags);
		window_seat_dispatch(seat,&batch);
		free(retired);
		retired=NULL;
		if(r!=EAGAIN){
			free(replacement);
			return r;
		}
		free(replacement);
		replacement=NULL;
		flags=spinlock_lock_irqsave(&compositor->lock);
		replacement_capacity=seat->source_capacity?:WINDOW_SEAT_INITIAL_INPUTS;
		spinlock_unlock_irqrestore(&compositor->lock,flags);
		if(replacement_capacity>SIZE_MAX/2U)RET(EOVERFLOW);
		replacement_capacity*=2U;
		if(replacement_capacity>SIZE_MAX/sizeof(*replacement))RET(EOVERFLOW);
		if(unlikely(!(replacement=zalloc(replacement_capacity*sizeof(*replacement)))))RET(ENOMEM);
	}
}

static bool window_seat_touch_allowed(
	window_seat*seat,const window_seat_touch*touch
){
	if(!seat||!touch||!seat->compositor)return false;
	return window_output_pixel_allowed(
		seat->compositor->display,touch->global_x,touch->global_y
	);
}

static void window_seat_touch_flush_locked(
	window_seat*seat,window_seat_source*source,
	window_seat_batch*batch
){
	/* The lowest touch that went down or moved in this frame drags the pointer along. */
	bool follow=false;
	int64_t follow_x=0,follow_y=0;
	input_event_data follow_change={0};
	for(unsigned slot=0;slot<ARRAY_SIZE(source->touches);slot++){
		window_seat_touch*touch=&source->touches[slot];
		window_seat_event event;
		window_hit_info hit;
		if(source->gesture_quarantine_slots&BIT(slot)){
			if(touch->up_pending){
				source->gesture_quarantine_slots&=~BIT(slot);
				if(touch->delivered||touch->terminal_pending)
					if(seat->active_touches)seat->active_touches--;
				touch->active=false;
				touch->delivered=false;
				touch->terminal_pending=false;
				touch->delivered_gesture=0;
				touch->delivered_gesture_source=NULL;
				touch->up_pending=false;
				touch->tracking_id=-1;
			}
			touch->down_pending=false;
			touch->position_changed=false;
			continue;
		}
		if(touch->cancel_pending){
			bool restart=touch->active;
			if(window_seat_gesture_slot_locked(seat,source,slot))
				window_seat_gesture_reset_locked(seat,batch);
			window_seat_cancel_touch_locked(seat,source,slot,&touch->change,batch);
			touch->cancel_pending=false;
			if(restart){
				touch->active=true;
				touch->down_pending=true;
			}
		}
		if(touch->down_pending&&touch->active&&touch->x_valid&&touch->y_valid){
			if(window_seat_touch_allowed(seat,touch)&&
				window_hit_test_locked(seat->compositor,touch->global_x,touch->global_y,NULL,&hit)==0){
				touch->target_info=hit.window;
				touch->target_id=hit.window.config.id;
				touch->region=hit.region;
				touch->target_valid=true;
				window_seat_focus_locked(seat,&hit.window,source->device,&touch->change,batch);
				event=window_seat_event_create(
					seat,WINDOW_SEAT_EVENT_TOUCH_DOWN,source->device,&touch->change
				);
		event.slot=slot;
		event.contact_generation=touch->contact_generation;
				window_seat_fill_target(
					&event,&touch->target_info,touch->global_x,touch->global_y,touch->region
				);
						if(seat->gesture.active&&
							(!source->trusted_direct||touch->tool_type!=MT_TOOL_FINGER))
						window_seat_gesture_reset_locked(seat,batch);
					if(window_seat_gesture_start_locked(seat,source,touch,&event,batch)){
					/* The gate owns this contact until it resolves the prefix. */
				}else if(window_seat_gesture_slot_locked(seat,source,slot)){
					(void)window_seat_gesture_append_locked(
						seat,source,touch,&event,WINDOW_SEAT_GESTURE_UPDATE,batch
					);
						}else if(seat->gesture.active&&source->trusted_direct&&
							touch->tool_type==MT_TOOL_FINGER&&
							window_seat_gesture_region_locked(
								seat,event.global_x,event.global_y)){
						(void)window_seat_gesture_append_locked(
							seat,source,touch,&event,WINDOW_SEAT_GESTURE_UPDATE,batch
						);
				}else{
					touch->delivered=true;
					seat->active_touches++;
					(void)window_seat_batch_add(batch,&event);
				}
			}
		}else if(touch->active&&touch->position_changed){
			if(!window_seat_touch_allowed(seat,touch)){
				if(window_seat_gesture_slot_locked(seat,source,slot))
					window_seat_gesture_reset_locked(seat,batch);
				window_seat_cancel_touch_locked(seat,source,slot,&touch->change,batch);
			}else{
				event=window_seat_event_create(
					seat,WINDOW_SEAT_EVENT_TOUCH_MOTION,source->device,&touch->change
				);
				event.slot=slot;
				event.contact_generation=touch->contact_generation;
				window_seat_fill_target(
					&event,&touch->target_info,touch->global_x,touch->global_y,touch->region
				);
				if(touch->delivered_gesture){
					event.gesture=touch->delivered_gesture;
					event.gesture_source=touch->delivered_gesture_source;
					event.gesture_target=true;
				}
				if(window_seat_gesture_slot_locked(seat,source,slot))
					(void)window_seat_gesture_append_locked(
						seat,source,touch,&event,WINDOW_SEAT_GESTURE_UPDATE,batch
					);
				else if(touch->delivered){
					if(source->gesture_replay_slots&BIT(slot))event.gesture_replay=true;
					(void)window_seat_batch_add(batch,&event);
				}
			}
		}
		if(!follow&&touch->active&&touch->delivered&&(touch->down_pending||touch->position_changed)){
			follow=true;
			follow_x=touch->global_x,follow_y=touch->global_y;
			follow_change=touch->change;
		}
		if(touch->up_pending){
			event=window_seat_event_create(
				seat,WINDOW_SEAT_EVENT_TOUCH_UP,source->device,&touch->change
			);
			event.slot=slot;
			event.contact_generation=touch->contact_generation;
			window_seat_fill_target(
				&event,&touch->target_info,
				touch->x_valid?touch->global_x:seat->pointer_x,
				touch->y_valid?touch->global_y:seat->pointer_y,touch->region
			);
			if(touch->delivered_gesture){
				event.gesture=touch->delivered_gesture;
				event.gesture_source=touch->delivered_gesture_source;
				event.gesture_target=true;
			}
			if(window_seat_gesture_slot_locked(seat,source,slot)){
				(void)window_seat_gesture_append_locked(
					seat,source,touch,&event,WINDOW_SEAT_GESTURE_END,batch
				);
				window_seat_gesture_remove_slot_locked(seat,source,slot);
			}else if(touch->delivered||touch->terminal_pending){
				if(source->gesture_replay_slots&BIT(slot))event.gesture_replay=true;
				(void)window_seat_batch_add(batch,&event);
				if(seat->active_touches)seat->active_touches--;
				source->gesture_replay_slots&=~BIT(slot);
				touch->terminal_pending=false;
				touch->delivered_gesture=0;
				touch->delivered_gesture_source=NULL;
			}
			if(seat->gesture.active&&seat->gesture.claimed&&!seat->gesture.slots)
				window_seat_gesture_clear_locked(seat);
			touch->active=false;
			if(!touch->terminal_pending)touch->delivered=false;
			touch->target_valid=false;
			touch->target_id=WINDOW_SEAT_TARGET_NONE;
			touch->tracking_id=-1;
			touch->x_valid=false;
			touch->y_valid=false;
			touch->panel_x_valid=false;
			touch->panel_y_valid=false;
		}
		touch->down_pending=false;
		touch->up_pending=false;
		touch->position_changed=false;
	}
	if(follow){
		seat->pointer_placed=true;
		seat->pointer_visible=false;
		window_seat_pointer_update_locked(seat,follow_x,follow_y,source->device,&follow_change,true,batch);
	}
}

int window_seat_set_gesture_owner(
	window_seat*seat,const window_seat_gesture_owner*owner
){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor||!owner))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else if(owner->generation<seat->gesture.owner.generation)r=ESTALE;
	else if(owner->generation==seat->gesture.owner.generation&&
		!window_seat_gesture_owner_equal(&seat->gesture.owner,owner))r=ESTALE;
	else{
		if(!window_seat_gesture_owner_equal(&seat->gesture.owner,owner)){
			if(seat->gesture.active)window_seat_gesture_reset_locked(seat,&batch);
			seat->gesture.owner=*owner;
			seat->gesture.region_count=0;
			seat->gesture.generation++;
		}
	}
	window_seat_batch_arm_locked(seat,&batch);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
	if(!r&&batch.overflow)r=EOVERFLOW;
	return r;
}

int window_seat_set_gesture_regions(
	window_seat*seat,const window_seat_gesture_region*regions,size_t count,
	bool provisional,const window_seat_gesture_owner*owner
){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor||count>WINDOW_SEAT_GESTURE_MAX_REGIONS||
		(count&&!regions)))RET(EINVAL);
	for(size_t index=0;index<count;index++){
		const window_seat_gesture_region*region=&regions[index];
		if(!region->width||!region->height||region->width>(uint64_t)INT64_MAX||
			region->height>(uint64_t)INT64_MAX||
			(region->x>INT64_MAX-(int64_t)region->width)||
			(region->y>INT64_MAX-(int64_t)region->height))RET(EINVAL);
	}
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else if(!window_seat_gesture_owner_equal(&seat->gesture.owner,owner))r=EPERM;
	else{
		if(seat->gesture.active)window_seat_gesture_reset_locked(seat,&batch);
		if(count)memcpy(seat->gesture.regions,regions,count*sizeof(*regions));
		seat->gesture.region_count=count;
		seat->gesture.provisional_mode=provisional;
		seat->gesture.generation++;
	}
	window_seat_batch_arm_locked(seat,&batch);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
	if(!r&&batch.overflow)r=EOVERFLOW;
	return r;
}

static window_seat_touch*window_seat_gesture_touch_locked(
	window_seat*seat,window_seat_source*source,unsigned slot
){
	(void)seat;
	if(!source||slot>=ARRAY_SIZE(source->touches))return NULL;
	return &source->touches[slot];
}

static void window_seat_gesture_pass_locked(
	window_seat*seat,window_seat_batch*batch
){
	if(!seat||!batch||!seat->gesture.active)return;
	for(unsigned index=0;index<seat->gesture.prefix_count;index++){
		window_seat_event delivered=seat->gesture.prefix[index];
		const window_seat_event*event=&delivered;
		window_seat_source*source=window_seat_gesture_source_for_device_locked(
			seat,event->gesture_source?:seat->gesture.source->device
		);
		window_seat_touch*touch;
		int contact_index=source?window_seat_gesture_contact_index_locked(
			seat,source,event->slot,false):-1;
		delivered.gesture=seat->gesture.stream;
		delivered.gesture_generation=seat->gesture.stream_owner.generation;
		delivered.gesture_owner=seat->gesture.stream_owner.identity;
		delivered.gesture_source=source?source->device:NULL;
		delivered.gesture_target=true;
		delivered.gesture_replay=true;
		if(source&&event->type==WINDOW_SEAT_EVENT_TOUCH_DOWN&&event->slot<32U&&
			contact_index>=0&&(seat->gesture.delivered_slots&BIT(contact_index))){
			touch=window_seat_gesture_touch_locked(seat,source,event->slot);
			if(touch)touch->terminal_pending=false;
			continue;
		}
		if(!source||event->slot>=32U||!(touch=window_seat_gesture_touch_locked(
			seat,source,event->slot)))
			goto add;
		if(event->type==WINDOW_SEAT_EVENT_TOUCH_DOWN&&touch->active&&!touch->delivered){
			touch->delivered=true;
			touch->delivered_gesture=seat->gesture.stream;
			touch->delivered_gesture_source=source->device;
			seat->active_touches++;
		}
		if(event->type==WINDOW_SEAT_EVENT_TOUCH_UP&&
			(touch->delivered||touch->terminal_pending)){
			if(!window_seat_batch_add(batch,event))break;
			touch->delivered=false;
			touch->terminal_pending=false;
			touch->delivered_gesture=0;
			touch->delivered_gesture_source=NULL;
			if(seat->active_touches)seat->active_touches--;
			continue;
		}
	add:
		if(!window_seat_batch_add(batch,event))break;
	}
	for(unsigned index=0;index<ARRAY_SIZE(seat->gesture.contact_source);index++){
		window_seat_source*source=seat->gesture.contact_source[index];
		unsigned slot=seat->gesture.contact_slot[index];
		if(!(seat->gesture.slots&BIT(index))||!source||slot>=32U)continue;
		if(batch->overflow)source->gesture_quarantine_slots|=BIT(slot);
		source->gesture_replay_slots|=BIT(slot);
	}
	window_seat_gesture_notice_locked(
		seat,seat->gesture.source,NULL,NULL,WINDOW_SEAT_GESTURE_RESET,batch
	);
	window_seat_gesture_clear_locked(seat);
}

void window_seat_gesture_expire_locked(
	window_seat*seat,window_seat_batch*batch
){
	uint64_t now;
	if(!seat||!batch||!seat->gesture.active)return;
	now=window_seat_gesture_now(seat);
	if(!seat->gesture.claimed&&seat->gesture.deadline_ms&&
		now>=seat->gesture.deadline_ms)
		window_seat_gesture_pass_locked(seat,batch);
	else if(seat->gesture.claimed&&seat->gesture.claimed_deadline_ms&&
		now>=seat->gesture.claimed_deadline_ms)
		window_seat_gesture_reset_locked(seat,batch);
}

void window_seat_gesture_timer_fn(ktimer*timer){
	window_seat*seat=container_of(timer,window_seat,gesture_timer);
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	uintn_t flags;
	if(!compositor)return;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(window_seat_valid_locked(seat)&&!seat->stopping){
		window_seat_gesture_expire_locked(seat,&batch);
		window_seat_batch_arm_locked(seat,&batch);
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
}

int window_seat_resolve_gesture(
	window_seat*seat,uint64_t gesture,bool claim,
	const window_seat_gesture_owner*owner
){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor||!gesture))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else if(!window_seat_gesture_owner_equal(&seat->gesture.owner,owner))r=EPERM;
	else if(!seat->gesture.active||seat->gesture.stream!=gesture)r=ESTALE;
	else if(!window_seat_gesture_owner_equal(&seat->gesture.stream_owner,owner))r=EPERM;
	else if(seat->gesture.claimed)r=EALREADY;
	else if(window_seat_gesture_now(seat)>=seat->gesture.deadline_ms){
		if(claim){
			window_seat_gesture_pass_locked(seat,&batch);
			r=ESTALE;
		}else window_seat_gesture_pass_locked(seat,&batch);
	}
	else if(claim){
		window_seat_gesture_cancel_prefix_locked(seat,&batch);
		seat->gesture.claimed=true;
		seat->gesture.claimed_deadline_ms=window_seat_gesture_now(seat)+5000U;
		window_seat_gesture_arm(seat,seat->gesture.claimed_deadline_ms);
		seat->gesture.prefix_count=0;
		seat->gesture.delivered_slots=0;
		if(!seat->gesture.slots)window_seat_gesture_clear_locked(seat);
	}else{
		window_seat_gesture_pass_locked(seat,&batch);
	}
	window_seat_batch_arm_locked(seat,&batch);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
	if(!r&&batch.overflow)r=EOVERFLOW;
	return r;
}

int window_seat_gesture_manager_overflow(
	window_seat*seat,const window_seat_gesture_owner*owner
){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor||!owner))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else if(!window_seat_gesture_owner_equal(&seat->gesture.owner,owner))r=ESTALE;
	else if(seat->gesture.active)window_seat_gesture_reset_locked(seat,&batch);
	window_seat_batch_arm_locked(seat,&batch);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
	if(!r&&batch.overflow)r=EOVERFLOW;
	return r;
}

int window_seat_gesture_target_overflow(
	window_seat*seat,const window_seat_event*event
){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	window_seat_source*source;
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor||!event||!event->gesture_target||!event->gesture_source))
		RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else if(!(source=window_seat_find_source_locked(seat,event->gesture_source,false)))r=ESTALE;
	else if(event->slot>=ARRAY_SIZE(source->touches))r=ERANGE;
	else if(event->contact_generation&&
		source->touches[event->slot].contact_generation!=event->contact_generation)r=ESTALE;
	else if(event->type==WINDOW_SEAT_EVENT_TOUCH_UP||
		event->type==WINDOW_SEAT_EVENT_TOUCH_CANCEL){
		source->gesture_quarantine_slots&=~BIT(event->slot);
		source->gesture_replay_slots&=~BIT(event->slot);
	}else{
		source->gesture_quarantine_slots|=BIT(event->slot);
		if(source->touches[event->slot].delivered_gesture==event->gesture){
			/* The queue dropped an event after the app saw this contact. Send
			 * a terminal cancel now, then clear both one-shot fences. */
			window_seat_cancel_touch_locked(
				seat,source,event->slot,&source->touches[event->slot].change,&batch
			);
			source->gesture_quarantine_slots&=~BIT(event->slot);
			source->gesture_replay_slots&=~BIT(event->slot);
		}
	}
	window_seat_batch_arm_locked(seat,&batch);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
	return r;
}

static void window_seat_pointer_focus_locked(
	window_seat*seat,window_seat_source*source,
	const input_event_data*input,window_seat_batch*batch
){
	window_info*target=seat->pointer_focus_valid?&seat->pointer_focus_info:NULL;
	window_seat_focus_locked(seat,target,source->device,input,batch);
}

static void window_seat_pointer_button_locked(
	window_seat*seat,window_seat_source*source,
	const input_event_data*input,window_seat_batch*batch
){
	window_seat_event event={0};
	window_info*target;
	unsigned button=(unsigned)window_seat_pointer_button_index(source,input->code);
	uint32_t bit=(uint32_t)BIT(button);
	if(input->value==1){
		if(source->pressed_buttons&bit)return;
		if(!seat->pointer_button_count){
			window_seat_pointer_update_locked(
				seat,seat->pointer_x,seat->pointer_y,
				source->device,input,false,batch
			);
			if(seat->pointer_focus_valid){
				seat->pointer_grab_info=seat->pointer_focus_info;
				seat->pointer_grab_id=seat->pointer_focus_id;
				seat->pointer_grab_region=seat->pointer_focus_region;
				seat->pointer_grab_valid=true;
			}
			window_seat_pointer_focus_locked(seat,source,input,batch);
		}
		source->pressed_buttons|=bit;
		seat->pointer_button_count++;
	}else{
		if(!(source->pressed_buttons&bit))return;
		source->pressed_buttons&=~bit;
		if(seat->pointer_button_count)seat->pointer_button_count--;
	}
	target=seat->pointer_grab_valid?&seat->pointer_grab_info:(seat->pointer_focus_valid?&seat->pointer_focus_info:NULL);
	if(target){
		event=window_seat_event_create(seat,WINDOW_SEAT_EVENT_POINTER_BUTTON,source->device,input);
		window_seat_fill_target(
			&event,target,seat->pointer_x,seat->pointer_y,
			seat->pointer_grab_valid?seat->pointer_grab_region:seat->pointer_focus_region
		);
		(void)window_seat_batch_add(batch,&event);
	}
	{
		static unsigned buttons;
		if(__atomic_fetch_add(&buttons,1,__ATOMIC_RELAXED)<8U)
			log_verb(
				"window-seat: button code=%u value=%d target=%u vis=%d z=%d local=%"FMT_64",%"FMT_64,
				input->code,input->value,
				target?target->config.id:0U,
				target&&target->config.visible?1:0,
				target?target->z:0,
				target?event.local_x:0,target?event.local_y:0
			);
	}
	if(input->value==0&&!seat->pointer_button_count){
		seat->pointer_grab_valid=false;
		seat->pointer_grab_id=WINDOW_SEAT_TARGET_NONE;
		window_seat_pointer_update_locked(
			seat,seat->pointer_x,seat->pointer_y,
			source->device,input,false,batch
		);
	}
}

static unsigned window_seat_pressed_button_count(uint32_t buttons){
	unsigned count=0;
	while(buttons)count+=buttons&1U,buttons>>=1;
	return count;
}

static void window_seat_source_buttons_reset_locked(
	window_seat*seat,window_seat_source*source,
	const input_event_data*input,window_seat_batch*batch
){
	unsigned pressed=window_seat_pressed_button_count(source->pressed_buttons);
	window_seat_event event;
	source->pressed_buttons=0;
	source->button_count=0;
	if(!pressed)return;
	if(pressed>=seat->pointer_button_count)seat->pointer_button_count=0;
	else seat->pointer_button_count-=pressed;
	if(seat->pointer_button_count)return;
	if(seat->pointer_grab_valid){
		event=window_seat_event_create(seat,WINDOW_SEAT_EVENT_POINTER_CANCEL,source->device,input);
		window_seat_fill_target(
			&event,&seat->pointer_grab_info,
			seat->pointer_x,seat->pointer_y,seat->pointer_grab_region
		);
		(void)window_seat_batch_add(batch,&event);
	}
	seat->pointer_grab_valid=false;
	seat->pointer_grab_id=WINDOW_SEAT_TARGET_NONE;
	seat->pointer_grab_region=0;
	window_seat_pointer_update_locked(
		seat,seat->pointer_x,seat->pointer_y,
		source->device,input,false,batch
	);
}

static int window_seat_axis_value(int64_t value){
	return (int)MIN(MAX(value,(int64_t)INT_MIN),(int64_t)INT_MAX);
}

static void window_seat_dial_flush_locked(
	window_seat*seat,window_seat_source*source,window_seat_batch*batch
){
	window_seat_event event;
	if(!source->dial_steps)return;
	source->dial_change.type=EV_REL;
	source->dial_change.code=REL_DIAL;
	source->dial_change.value=window_seat_axis_value(source->dial_steps);
	source->dial_steps=0;
	if(!seat->keyboard_focus_valid)return;
	event=window_seat_event_create(seat,WINDOW_SEAT_EVENT_ROTARY,source->device,&source->dial_change);
	window_seat_fill_target(&event,&seat->keyboard_focus_info,seat->pointer_x,seat->pointer_y,0);
	(void)window_seat_batch_add(batch,&event);
}

static void window_seat_pointer_axis_locked(
	window_seat*seat,window_seat_source*source,int64_t value,
	input_event_data input,window_seat_batch*batch
){
	window_info*target=seat->pointer_grab_valid?&seat->pointer_grab_info:(seat->pointer_focus_valid?&seat->pointer_focus_info:NULL);
	window_seat_event event;
	if(!value||!target)return;
	input.value=window_seat_axis_value(value);
	event=window_seat_event_create(seat,WINDOW_SEAT_EVENT_POINTER_AXIS,source->device,&input);
	window_seat_fill_target(
		&event,target,seat->pointer_x,seat->pointer_y,
		seat->pointer_grab_valid?seat->pointer_grab_region:seat->pointer_focus_region
	);
	(void)window_seat_batch_add(batch,&event);
}

static int window_seat_pointer_flush_locked(
	window_seat*seat,window_seat_source*source,
	window_seat_batch*batch
){
	screen_info output;
	int64_t x=seat->pointer_x,y=seat->pointer_y;
	int64_t destination_x,destination_y;
	int64_t vertical_value=0,horizontal_value=0;
	input_event_data vertical_change={0},horizontal_change={0};
	window_seat_touchpad_motion touchpad={0};
	bool touchpad_handled=false;
	bool vertical,horizontal;
	uint32_t output_rotation=0;
	int r;
	if((r=window_seat_output_info(seat,&output,&output_rotation))!=0)return r;
	if(source->touchpad_multitouch){
		touchpad_handled=window_seat_touchpad_frame(
			source,output.width,output.height,&touchpad
		);
		if(touchpad.vertical.value)window_seat_axis_accumulate(&source->vertical_axis,&touchpad.vertical);
		if(touchpad.horizontal.value)window_seat_axis_accumulate(&source->horizontal_axis,&touchpad.horizontal);
		if(touchpad.tap.code&&source->button_count+2U<=ARRAY_SIZE(source->buttons)){
			input_event_data release=touchpad.tap;
			release.value=0;
			source->buttons[source->button_count++]=touchpad.tap;
			source->buttons[source->button_count++]=release;
			seat->pointer_visible=true;
		}
		if(touchpad_handled){
			source->absolute_x_changed=false;
			source->absolute_y_changed=false;
			source->pointer_changed=false;
			if(touchpad.dx||touchpad.dy){
				source->relative_x=window_seat_add_saturated(source->relative_x,touchpad.dx);
				source->relative_y=window_seat_add_saturated(source->relative_y,touchpad.dy);
				source->pointer_change=touchpad.pointer;
				source->pointer_changed=true;
			}
		}
	}
	vertical=window_seat_axis_resolve(&source->vertical_axis,&vertical_value,&vertical_change);
	horizontal=window_seat_axis_resolve(&source->horizontal_axis,&horizontal_value,&horizontal_change);
	if(source->absolute_x_changed||source->absolute_y_changed){
		/* Absolute devices report against the scanout, before the output rotation. */
		uint32_t rotation=output_rotation;
		bool swap=rotation==90||rotation==270;
		int64_t sx,sy;
		window_seat_scanout_point(rotation,output.width,output.height,x,y,&sx,&sy);
		if(source->absolute_x_changed)
			sx=window_seat_map_axis(source->device,ABS_X,source->absolute_x,swap?output.height:output.width);
		if(source->absolute_y_changed)
			sy=window_seat_map_axis(source->device,ABS_Y,source->absolute_y,swap?output.width:output.height);
		window_seat_logical_point(rotation,output.width,output.height,sx,sy,&x,&y);
	}
	destination_x=window_seat_add_saturated(x,source->relative_x);
	destination_y=window_seat_add_saturated(y,source->relative_y);
	if(touchpad_handled){
		source->touchpad_boundary_valid=false;
		if(source->pointer_changed&&(destination_x<0||destination_x>=(int64_t)output.width)){
			source->touchpad_boundary_x=destination_x;
			source->touchpad_boundary_y=destination_y;
			source->touchpad_boundary_valid=true;
		}
	}
	x=MIN(MAX(destination_x,0),(int64_t)output.width-1);
	y=MIN(MAX(destination_y,0),(int64_t)output.height-1);
	if(source->pointer_changed){
		static unsigned placed;
		seat->pointer_placed=true;
		seat->pointer_visible=true;
		if(__atomic_fetch_add(&placed,1,__ATOMIC_RELAXED)<8U)
			log_verb(
				"window-seat: pointer %s -> %"FMT_64",%"FMT_64,
				source->device->name?:"?",(int64_t)x,(int64_t)y
			);
		window_seat_pointer_update_locked(seat,x,y,source->device,&source->pointer_change,true,batch);
	}else if(seat->pointer_placed&&(source->button_count||vertical||horizontal))
		window_seat_pointer_update_locked(seat,x,y,source->device,NULL,false,batch);
	for(unsigned index=0;index<source->button_count;index++)
		window_seat_pointer_button_locked(seat,source,&source->buttons[index],batch);
	if(vertical)window_seat_pointer_axis_locked(seat,source,vertical_value,vertical_change,batch);
	if(horizontal)window_seat_pointer_axis_locked(seat,source,horizontal_value,horizontal_change,batch);
	source->relative_x=0;
	source->relative_y=0;
	window_seat_axis_reset(&source->vertical_axis);
	window_seat_axis_reset(&source->horizontal_axis);
	source->button_count=0;
	source->absolute_x_changed=false;
	source->absolute_y_changed=false;
	source->pointer_changed=false;
	return 0;
}

bool window_seat_take_touchpad_handoff(
	window_seat*seat,input_dev*device,window_seat_touchpad_handoff*handoff
){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_source*source;
	uintn_t flags;
	bool ready=false;
	if(unlikely(!compositor||!device||!handoff))return false;
	memzero(handoff,sizeof(*handoff));
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(window_seat_valid_locked(seat)&&!seat->stopping&&
		(source=window_seat_find_source_locked(seat,device,false))&&
		source->touchpad_multitouch&&source->touchpad_boundary_valid){
		handoff->input=source->pointer_change;
		handoff->x=source->touchpad_boundary_x;
		handoff->y=source->touchpad_boundary_y;
		handoff->current_slot=source->current_slot;
		for(unsigned slot=0;slot<ARRAY_SIZE(source->touches);slot++){
			window_seat_touch*touch=&source->touches[slot];
			handoff->contacts[slot]=(window_seat_touchpad_contact){
				.x=touch->global_x,
				.y=touch->global_y,
				.tracking_id=touch->tracking_id,
				.active=touch->active,
				.x_valid=touch->x_valid,
				.y_valid=touch->y_valid,
			};
		}
		window_seat_touchpad_reset(source);
		ready=true;
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return ready;
}

int window_seat_accept_touchpad_handoff(
	window_seat*seat,input_dev*device,const window_seat_touchpad_handoff*handoff
){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_touchpad_motion baseline;
	window_seat_source*source;
	screen_info output;
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor||!device||!handoff))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else if(unlikely(!(source=window_seat_find_source_locked(seat,device,false))||!source->touchpad_multitouch))r=ENOENT;
	else if((r=window_seat_output_info(seat,&output,NULL))==0){
		window_seat_touchpad_reset(source);
		source->current_slot=MIN(handoff->current_slot,(unsigned)ARRAY_SIZE(source->touches)-1U);
		source->touchpad_change=handoff->input;
		for(unsigned slot=0;slot<ARRAY_SIZE(source->touches);slot++){
			const window_seat_touchpad_contact*contact=&handoff->contacts[slot];
			window_seat_touch*touch=&source->touches[slot];
			touch->global_x=contact->x;
			touch->global_y=contact->y;
			touch->tracking_id=contact->tracking_id;
			touch->target_id=WINDOW_SEAT_TARGET_NONE;
			touch->active=contact->active;
			touch->x_valid=contact->x_valid;
			touch->y_valid=contact->y_valid;
		}
		(void)window_seat_touchpad_frame(source,output.width,output.height,&baseline);
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
}

static void window_seat_keyboard_key_locked(
	window_seat*seat,window_seat_source*source,
	const input_event_data*input,window_seat_batch*batch
){
	window_seat_event event;
	uint32_t lock=0;
	bool ime_focus=seat->keyboard_focus_valid&&
		seat->keyboard_focus_info.config.role==WINDOW_ROLE_IME;
	if(source&&source->gamepad&&input->code<=KEY_MAX){
		if(input->value){
			if(ime_focus)source->ime_consumed[input->code]=1;
		}else if(source->ime_consumed[input->code]){
			source->ime_consumed[input->code]=0;
			if(!ime_focus)return;
		}
	}
	/* Lock keys belong to the seat, so every window and every keyboard LED agree. */
	if(input->value==1){
		if(input->code==KEY_CAPSLOCK)lock=WINDOW_LOCK_CAPS;
		else if(input->code==KEY_NUMLOCK)lock=WINDOW_LOCK_NUM;
		else if(input->code==KEY_SCROLLLOCK)lock=WINDOW_LOCK_SCROLL;
	}
	if(lock){
		seat->locks^=lock;
		seat->leds_pending=true;
	}
	event=window_seat_event_create(seat,WINDOW_SEAT_EVENT_KEYBOARD_KEY,
		source?source->device:NULL,input);
	if(seat->keyboard_focus_valid)
		window_seat_fill_target(&event,&seat->keyboard_focus_info,seat->pointer_x,seat->pointer_y,0);
	(void)window_seat_batch_add(batch,&event);
}

static void window_seat_gamepad_event_locked(
	window_seat*seat,window_seat_source*source,
	const input_event_data*input,window_seat_batch*batch
){
	window_seat_event event;
	bool ime_focus=seat->keyboard_focus_valid&&
		seat->keyboard_focus_info.config.role==WINDOW_ROLE_IME;
	if(input->type==EV_KEY&&input->code<=KEY_MAX){
		if(input->value){
			if(ime_focus)source->ime_consumed[input->code]=1;
		}else if(source->ime_consumed[input->code]){
			source->ime_consumed[input->code]=0;
			if(!ime_focus)return;
		}
	}
	if(!seat->keyboard_focus_valid)return;
	event=window_seat_event_create(seat,WINDOW_SEAT_EVENT_GAMEPAD,source->device,input);
	event.source_instance=source->source_instance;
	window_seat_fill_target(
		&event,&seat->keyboard_focus_info,seat->pointer_x,seat->pointer_y,0
	);
	(void)window_seat_batch_add(batch,&event);
}

static void window_seat_touch_position_locked(
	window_seat*seat,window_seat_source*source,
	unsigned code,const input_event_data*input
){
	window_seat_touch*touch=&source->touches[source->multitouch?source->current_slot:0];
	screen_info output;
	unsigned axis=source->multitouch?(code==ABS_MT_POSITION_X?ABS_MT_POSITION_X:ABS_MT_POSITION_Y):(code==ABS_X?ABS_X:ABS_Y);
	uint32_t rotation;
	bool swap;
	int64_t x,y;
	if(window_seat_output_info(seat,&output,&rotation)!=0)return;
	/* Touch panels report against the scanout; each logical axis follows one scanout axis. */
	swap=rotation==90||rotation==270;
	if(code==ABS_X||code==ABS_MT_POSITION_X){
		touch->panel_x=window_seat_map_axis(source->device,axis,input->value,swap?output.height:output.width);
		touch->panel_x_valid=true;
	}else{
		touch->panel_y=window_seat_map_axis(source->device,axis,input->value,swap?output.width:output.height);
		touch->panel_y_valid=true;
	}
	/* Controller to panel (the driver), panel to scanout (the mirror), scanout to logical. */
	int64_t sx,sy;
	window_seat_unmirror_point(seat,swap?output.height:output.width,swap?output.width:output.height,
		touch->panel_x,touch->panel_y,&sx,&sy);
	window_seat_logical_point(rotation,output.width,output.height,sx,sy,&x,&y);
	touch->x_valid=swap?touch->panel_y_valid:touch->panel_x_valid;
	touch->y_valid=swap?touch->panel_x_valid:touch->panel_y_valid;
	if(touch->x_valid)touch->global_x=x;
	if(touch->y_valid)touch->global_y=y;
	touch->position_changed=true;
	touch->change=*input;
}

static void window_seat_touch_tracking_locked(
	window_seat*seat,window_seat_source*source,const input_event_data*input,
	window_seat_batch*batch
){
	window_seat_touch*touch=&source->touches[source->multitouch?source->current_slot:0];
	if(input->value>=0){
		if(touch->active&&touch->tracking_id!=input->value){
			if(seat->gesture.active&&window_seat_gesture_slot_locked(
				seat,source,source->current_slot))
				window_seat_gesture_reset_locked(seat,batch);
			touch->cancel_pending=touch->delivered;
			touch->down_pending=true;
			touch->contact_generation=++source->next_contact_generation;
			if(!touch->contact_generation)touch->contact_generation=++source->next_contact_generation;
		}else if(!touch->active){
			touch->down_pending=true;
			touch->contact_generation=++source->next_contact_generation;
			if(!touch->contact_generation)
				touch->contact_generation=++source->next_contact_generation;
			if(seat->gesture.active&&window_seat_gesture_slot_locked(
				seat,source,source->current_slot))
				window_seat_gesture_reset_locked(seat,batch);
			touch->delivered=false;
			touch->terminal_pending=false;
		}
		touch->active=true;
		touch->tracking_id=input->value;
		if(!touch->contact_generation){
			touch->contact_generation=++source->next_contact_generation;
			if(!touch->contact_generation)touch->contact_generation=++source->next_contact_generation;
		}
	}else if(touch->active){
		touch->active=false;
		touch->up_pending=true;
	}
	touch->change=*input;
}

static uint32_t window_seat_stylus_pressure(
	input_dev*device,unsigned code,int value
){
	return (uint32_t)window_seat_map_axis(device,code,value,65536U);
}

static int32_t window_seat_stylus_tilt(input_dev*device,unsigned code,int value){
	input_absinfo*info=&device->absinfo[code];
	int64_t minimum=info->minimum,maximum=info->maximum,limit;
	if(maximum<=minimum)return 0;
	if(value<minimum)value=(int)minimum;
	if(value>maximum)value=(int)maximum;
	if(minimum<0){
		limit=MAX(-minimum,maximum);
		if(!limit)return 0;
		return (int32_t)((int64_t)value*90000/limit);
	}
	return (int32_t)(((int64_t)value-minimum)*90000/(maximum-minimum));
}

static uint32_t window_seat_stylus_flags(const window_seat_source*source){
	uint32_t flags=0;
	if(source->stylus_tip||source->stylus_down_pending)flags|=WINDOW_STYLUS_TIP;
	if(source->stylus_eraser)flags|=WINDOW_STYLUS_ERASER;
	if(source->stylus_barrel)flags|=WINDOW_STYLUS_BARREL;
	if(source->stylus_in_range)flags|=WINDOW_STYLUS_IN_RANGE;
	return flags;
}

static void window_seat_stylus_clear_contact(window_seat_source*source){
	source->stylus_pressure=0;
	source->stylus_tilt_x=0;
	source->stylus_tilt_y=0;
}

static void window_seat_stylus_clear_position(window_seat_source*source){
	source->stylus_x=0;
	source->stylus_y=0;
	source->stylus_x_valid=false;
	source->stylus_y_valid=false;
}

static void window_seat_stylus_clear_stroke(window_seat_source*source){
	source->stylus_target_valid=false;
	source->stylus_target_id=WINDOW_SEAT_TARGET_NONE;
	source->stylus_region=0;
	source->stylus_delivered=false;
	source->stylus_tip=false;
	window_seat_stylus_clear_contact(source);
}

static bool window_seat_stylus_hit_locked(
	window_seat*seat,window_seat_source*source
){
	window_hit_info hit;
	if(!source->stylus_x_valid||!source->stylus_y_valid)return false;
	if(window_hit_test_locked(
		seat->compositor,source->stylus_x,source->stylus_y,NULL,&hit
	)!=0)return false;
	source->stylus_target_info=hit.window;
	source->stylus_target_id=hit.window.config.id;
	source->stylus_region=hit.region;
	source->stylus_target_valid=true;
	return true;
}

static void window_seat_stylus_event_locked(
	window_seat*seat,window_seat_source*source,
	window_seat_event_type type,window_seat_batch*batch
){
	window_seat_event event;
	if(type==WINDOW_SEAT_EVENT_STYLUS_CANCEL){
		if(!source->stylus_delivered)return;
	}else if(!source->stylus_target_valid)return;
	event=window_seat_event_create(seat,type,source->device,&source->stylus_change);
	event.stylus_flags=window_seat_stylus_flags(source);
	event.stylus_pressure=source->stylus_pressure;
	event.stylus_tilt_x=source->stylus_tilt_x;
	event.stylus_tilt_y=source->stylus_tilt_y;
	window_seat_fill_target(
		&event,&source->stylus_target_info,
		source->stylus_x,source->stylus_y,source->stylus_region
	);
	(void)window_seat_batch_add(batch,&event);
}

static void window_seat_stylus_flush_locked(
	window_seat*seat,window_seat_source*source,window_seat_batch*batch
){
	window_seat_event_type type=0;
	if(source->stylus_cancel_pending){
		if(source->stylus_delivered)type=WINDOW_SEAT_EVENT_STYLUS_CANCEL;
	}else if(source->stylus_down_pending){
		if(window_seat_stylus_hit_locked(seat,source)){
			window_seat_focus_locked(
				seat,&source->stylus_target_info,source->device,
				&source->stylus_change,batch
			);
			source->stylus_delivered=true;
			type=WINDOW_SEAT_EVENT_STYLUS_DOWN;
		}
	}else if(source->stylus_up_pending){
		if(source->stylus_delivered)type=WINDOW_SEAT_EVENT_STYLUS_UP;
	}else if(source->stylus_changed&&source->stylus_in_range){
		if(source->stylus_delivered||(!source->stylus_tip&&
			window_seat_stylus_hit_locked(seat,source)))
			type=WINDOW_SEAT_EVENT_STYLUS_MOTION;
	}
	if(type)window_seat_stylus_event_locked(seat,source,type,batch);
	if(source->stylus_up_pending||source->stylus_cancel_pending)
		window_seat_stylus_clear_stroke(source);
	source->stylus_changed=false;
	source->stylus_down_pending=false;
	source->stylus_up_pending=false;
	source->stylus_cancel_pending=false;
}

void window_seat_validate_stylus_locked(
	window_seat*seat,bool desktop_changed,
	const input_event_data*input,window_seat_batch*batch
){
	window_info info;
	for(size_t index=0;index<seat->source_capacity;index++){
		window_seat_source*source=&seat->sources[index];
		if(!source->used||!source->stylus)continue;
		if(source->stylus_delivered){
			if(!desktop_changed){
				if(source->stylus_target_id==WINDOW_SEAT_TARGET_NONE||
					window_seat_window_info_locked(
						seat,source->stylus_target_id,&info
					)!=0){
					source->stylus_cancel_pending=true;
					if(input)source->stylus_change=*input;
					window_seat_stylus_flush_locked(seat,source,batch);
					continue;
				}
				source->stylus_target_info=info;
				continue;
			}
			source->stylus_cancel_pending=true;
			if(input)source->stylus_change=*input;
			window_seat_stylus_flush_locked(seat,source,batch);
		}else if(source->stylus_target_valid){
			if(desktop_changed||window_seat_window_info_locked(
				seat,source->stylus_target_id,&info
			)!=0)source->stylus_target_valid=false;
			else source->stylus_target_info=info;
		}
	}
}

int window_seat_cancel_stylus(window_seat*seat,window*win){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor||!win))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else if(!window_valid_locked(win,compositor))r=ENOENT;
	else for(size_t index=0;index<seat->source_capacity;index++){
		window_seat_source*source=&seat->sources[index];
		if(!source->used||!source->stylus)continue;
		if(source->stylus_delivered&&source->stylus_target_id==win->id){
			source->stylus_cancel_pending=true;
			window_seat_stylus_flush_locked(seat,source,&batch);
		}else if(source->stylus_target_valid&&source->stylus_target_id==win->id)
			source->stylus_target_valid=false;
	}
	window_seat_batch_arm_locked(seat,&batch);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
	if(!r&&batch.overflow)r=EOVERFLOW;
	return r;
}

void window_seat_revoke_input(window_seat*seat,const window*keep,bool keyboard){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	uint32_t id=keep?keep->id:WINDOW_SEAT_TARGET_NONE;
	uintn_t flags;
	if(unlikely(!compositor))return;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(likely(window_seat_valid_locked(seat)&&!seat->stopping)){
		window_seat_gesture_reset_locked(seat,&batch);
		if(seat->pointer_grab_id!=id)window_seat_pointer_cancel_locked(seat,NULL,NULL,&batch);
		if(seat->pointer_focus_id!=id)window_seat_pointer_leave_locked(seat,NULL,NULL,&batch);
		for(size_t index=0;index<seat->source_capacity;index++){
			window_seat_source*source=&seat->sources[index];
			if(!source->used)continue;
			for(unsigned slot=0;slot<ARRAY_SIZE(source->touches);slot++)
				if(source->touches[slot].target_id!=id)
					window_seat_cancel_touch_locked(seat,source,slot,NULL,&batch);
			if(!source->stylus||source->stylus_target_id==id)continue;
			if(source->stylus_delivered){
				source->stylus_cancel_pending=true;
				window_seat_stylus_flush_locked(seat,source,&batch);
			}else source->stylus_target_valid=false;
		}
		if(keyboard&&seat->keyboard_focus_id!=id)window_seat_focus_locked(seat,NULL,NULL,NULL,&batch);
	}
	window_seat_batch_arm_locked(seat,&batch);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
}

static void window_seat_stylus_key_locked(
	window_seat_source*source,const input_event_data*input
){
	bool value=input->value!=0;
	switch(input->code){
	case BTN_TOOL_PEN:
		source->stylus_in_range=value;
		if(value)source->stylus_eraser=false;
		else if(source->stylus_tip||source->stylus_down_pending)
			source->stylus_cancel_pending=true;
		source->stylus_changed=true;
		break;
	case BTN_TOOL_RUBBER:
		source->stylus_in_range=value;
		if(value)source->stylus_eraser=true;
		else if(source->stylus_tip||source->stylus_down_pending)
			source->stylus_cancel_pending=true;
		source->stylus_changed=true;
		break;
	case BTN_TOUCH:
		if(value&&!source->stylus_tip){
			source->stylus_tip=true;
			source->stylus_in_range=true;
			source->stylus_down_pending=true;
		}else if(!value&&source->stylus_tip){
			source->stylus_tip=false;
			source->stylus_up_pending=true;
		}
		source->stylus_changed=true;
		break;
	case BTN_STYLUS:
		source->stylus_barrel=value;
		source->stylus_changed=true;
		break;
	default:return;
	}
	source->stylus_change=*input;
}

static void window_seat_source_reset_locked(
	window_seat*seat,window_seat_source*source,
	const input_event_data*input,window_seat_batch*batch
){
	window_seat_event event;
	input_event_data reset={.type=EV_SYN,.code=SYN_DROPPED};
	if(seat->gesture.active&&window_seat_gesture_source_locked(seat,source))
		window_seat_gesture_reset_locked(seat,batch);
	if(source->stylus&&(source->stylus_delivered||source->stylus_target_valid)){
		source->stylus_cancel_pending=true;
		if(input)source->stylus_change=*input;
		window_seat_stylus_flush_locked(seat,source,batch);
	}
	window_seat_stylus_clear_stroke(source);
	window_seat_stylus_clear_position(source);
	memzero(&source->stylus_change,sizeof(source->stylus_change));
	source->stylus_in_range=false;
	source->stylus_eraser=false;
	source->stylus_barrel=false;
	source->stylus_changed=false;
	source->stylus_down_pending=false;
	source->stylus_up_pending=false;
	source->stylus_cancel_pending=false;
	for(unsigned slot=0;slot<ARRAY_SIZE(source->touches);slot++){
		window_seat_cancel_touch_locked(seat,source,slot,input,batch);
		memzero(&source->touches[slot],sizeof(source->touches[slot]));
		source->touches[slot].tracking_id=-1;
		source->touches[slot].target_id=WINDOW_SEAT_TARGET_NONE;
	}
	source->gesture_quarantine_slots=0;
	source->gesture_replay_slots=0;
	if(source->touchpad_multitouch)window_seat_touchpad_reset(source);
	if(source->gamepad){
		memzero(source->ime_consumed,sizeof(source->ime_consumed));
	}
	window_seat_source_buttons_reset_locked(seat,source,input,batch);
	source->dial_steps=0;
	source->absolute_dial_seen=false;
	if(source->gamepad&&seat->keyboard_focus_valid){
		if(!input)input=&reset;
		event=window_seat_event_create(seat,WINDOW_SEAT_EVENT_GAMEPAD,source->device,input);
		event.source_instance=source->source_instance;
		window_seat_fill_target(&event,&seat->keyboard_focus_info,seat->pointer_x,seat->pointer_y,0);
		(void)window_seat_batch_add(batch,&event);
	}else if(window_seat_source_is_keyboard(source)&&seat->keyboard_focus_valid){
		event=window_seat_event_create(seat,WINDOW_SEAT_EVENT_KEYBOARD_RESET,source->device,input);
		window_seat_fill_target(&event,&seat->keyboard_focus_info,seat->pointer_x,seat->pointer_y,0);
		(void)window_seat_batch_add(batch,&event);
	}
	source->relative_x=0;
	source->relative_y=0;
	window_seat_axis_reset(&source->vertical_axis);
	window_seat_axis_reset(&source->horizontal_axis);
	source->absolute_x_changed=false;
	source->absolute_y_changed=false;
	source->pointer_changed=false;
	source->gesture_quarantine_slots=0;
	source->gesture_replay_slots=0;
}

void window_seat_reset_absolute_dials_locked(window_seat*seat){
	for(size_t index=0;index<seat->source_capacity;index++){
		window_seat_source*source=&seat->sources[index];
		if(!source->used)continue;
		source->dial_steps=0;
		source->absolute_dial_seen=false;
	}
}

void window_seat_reset_absolute_dials(window_seat*seat){
	window_compositor*compositor=seat?seat->compositor:NULL;
	uintn_t flags;
	if(unlikely(!compositor))return;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(window_seat_valid_locked(seat)&&!seat->stopping)
		window_seat_reset_absolute_dials_locked(seat);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
}

static int window_seat_route_abs_locked(
	window_seat*seat,window_seat_source*source,
	const input_event_data*input,window_seat_batch*batch
){
	bool multitouch_event=source->direct&&source->multitouch&&
		input->code>=ABS_MT_SLOT&&input->code<=ABS_MT_PRESSURE;
	if(input->code==ABS_RUDDER&&input_test_capability(source->device,EV_ABS,ABS_RUDDER)){
		input_absinfo*info=&source->device->absinfo[ABS_RUDDER];
		int64_t delta;
		int64_t range;
		if(!source->absolute_dial_seen){
			source->absolute_dial_value=input->value;
			source->absolute_dial_seen=true;
			return 0;
		}
		delta=(int64_t)input->value-source->absolute_dial_value;
		range=(int64_t)info->maximum-(int64_t)info->minimum+1;
		if(range>1){
			int64_t half=range/2;
			if(delta>half)delta-=range;
			else if(delta<-half)delta+=range;
		}
		source->absolute_dial_value=input->value;
		source->dial_steps=window_seat_add_saturated(source->dial_steps,delta);
		source->dial_change=*input;
		return 0;
	}
	if(source->stylus&&window_seat_stylus_active(source)&&!multitouch_event){
		screen_info output;
		if(input->code==ABS_X||input->code==ABS_Y){
			if(window_seat_output_info(seat,&output,NULL)!=0)return 0;
			if(input->code==ABS_X)source->stylus_x=window_seat_map_axis(
				source->device,ABS_X,input->value,output.width
			),source->stylus_x_valid=true;
			else source->stylus_y=window_seat_map_axis(
				source->device,ABS_Y,input->value,output.height
			),source->stylus_y_valid=true;
			source->stylus_changed=true;
			source->stylus_change=*input;
			/* A drawing tablet's pen still moves the cursor. */
			if(!source->direct){
				if(input->code==ABS_X){
					source->absolute_x=input->value;
					source->absolute_x_changed=true;
				}else{
					source->absolute_y=input->value;
					source->absolute_y_changed=true;
				}
				source->pointer_changed=true;
				source->pointer_change=*input;
			}
			return 0;
		}
		if(input->code==ABS_PRESSURE||input->code==ABS_MT_PRESSURE){
			source->stylus_pressure=window_seat_stylus_pressure(
				source->device,input->code,input->value
			);
			source->stylus_changed=true;
			source->stylus_change=*input;
			return 0;
		}
		if(input->code==ABS_TILT_X||input->code==ABS_TILT_Y){
			if(input->code==ABS_TILT_X)source->stylus_tilt_x=
				window_seat_stylus_tilt(source->device,input->code,input->value);
			else source->stylus_tilt_y=
				window_seat_stylus_tilt(source->device,input->code,input->value);
			source->stylus_changed=true;
			source->stylus_change=*input;
		}
		return 0;
	}
	if(source->direct){
		if(source->multitouch&&input->code==ABS_MT_SLOT){
			if(input->value<0||input->value>=(int)ARRAY_SIZE(source->touches))RET(ERANGE);
			source->current_slot=(unsigned)input->value;
		}else if(source->multitouch&&input->code==ABS_MT_TRACKING_ID)
				window_seat_touch_tracking_locked(seat,source,input,batch);
			else if(source->multitouch&&input->code==ABS_MT_TOOL_TYPE){
				if(input->value<MT_TOOL_FINGER||input->value>MT_TOOL_MAX)
					RET(ERANGE);
				source->touches[source->current_slot].tool_type=input->value;
			}
		else if(
			(source->multitouch&&(input->code==ABS_MT_POSITION_X||input->code==ABS_MT_POSITION_Y))||
			(!source->multitouch&&(input->code==ABS_X||input->code==ABS_Y))
		)window_seat_touch_position_locked(seat,source,input->code,input);
		return 0;
	}
	if(source->gamepad){
		window_seat_gamepad_event_locked(seat,source,input,batch);
		return 0;
	}
	if(!window_seat_source_is_pointer(source))return 0;
	if(source->touchpad_multitouch){
		int r=window_seat_touchpad_route_abs(source,input);
		if(r!=ENOENT)return r;
	}
	if(input->code==ABS_X){
		source->absolute_x=input->value;
		source->absolute_x_changed=true;
		source->pointer_changed=true;
		source->pointer_change=*input;
	}else if(input->code==ABS_Y){
		source->absolute_y=input->value;
		source->absolute_y_changed=true;
		source->pointer_changed=true;
		source->pointer_change=*input;
	}
	return 0;
}

static int window_seat_route_key_locked(
	window_seat*seat,window_seat_source*source,
	const input_event_data*input,window_seat_batch*batch
){
	if(source->stylus&&(
		input->code==BTN_TOOL_PEN||input->code==BTN_TOOL_RUBBER||
		input->code==BTN_STYLUS||
		(input->code==BTN_TOUCH&&window_seat_stylus_active(source)&&
			window_seat_stylus_contact(source))
	)){
		window_seat_stylus_key_locked(source,input);
		return 0;
	}
	if(source->direct){
		if(
			!source->multitouch&&
			(input->code==BTN_TOUCH||input->code==BTN_LEFT)&&
			(input->value==0||input->value==1)
			)window_seat_touch_tracking_locked(seat,source,input,NULL);
		/*
		 * A multitouch screen marks contacts with slots and BTN_TOUCH, so a
		 * mouse button it reports is a click of its own: one where the seat
		 * pointer is. A virtual machine that hands its pointer buttons to
		 * the touch device lost every click before.
		 */
		else if(
			source->multitouch&&input->code>=BTN_LEFT&&input->code<=BTN_TASK&&
			(input->value==0||input->value==1)
		)window_seat_pointer_button_locked(seat,source,input,batch);
		return 0;
	}
	if(source->gamepad){
		window_seat_gamepad_event_locked(seat,source,input,batch);
		return 0;
	}
	if(window_seat_source_is_pointer(source)){
		if(window_seat_pointer_button_index(source,input->code)>=0&&(input->value==0||input->value==1)){
			if(source->button_count>=ARRAY_SIZE(source->buttons))RET(EOVERFLOW);
			source->buttons[source->button_count++]=*input;
		}
		return 0;
	}
	if(window_seat_source_is_keyboard(source))window_seat_keyboard_key_locked(seat,source,input,batch);
	return 0;
}

static void window_seat_route_rel_locked(
	window_seat_source*source,const input_event_data*input
){
	if(input->code==REL_DIAL&&input_test_capability(source->device,EV_REL,REL_DIAL)){
		source->dial_steps=window_seat_add_saturated(source->dial_steps,input->value);
		source->dial_change=*input;
		return;
	}
	if(!window_seat_source_is_pointer(source))return;
	switch(input->code){
		case REL_X:
			source->relative_x=window_seat_add_saturated(source->relative_x,input->value);
			source->pointer_change=*input;
			source->pointer_changed=true;
		break;
		case REL_Y:
			source->relative_y=window_seat_add_saturated(source->relative_y,input->value);
			source->pointer_change=*input;
			source->pointer_changed=true;
		break;
		case REL_WHEEL:case REL_WHEEL_HI_RES:
			window_seat_axis_accumulate(&source->vertical_axis,input);
		break;
		case REL_HWHEEL:case REL_HWHEEL_HI_RES:
			window_seat_axis_accumulate(&source->horizontal_axis,input);
		break;
	}
}

int window_seat_route_input(
	window_seat*seat,input_dev*device,const input_event_data*input
){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	window_seat_source*source;
	uint32_t locks=0;
	bool leds=false;
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor||!device||!input||input->type>EV_MAX))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	/*
	 * Do not skip routing while compositor->updating. Present holds that flag
	 * across the GPU upload; dropping ABS/SYN there freezes the pointer.
	 */
	else if(unlikely(!(source=window_seat_find_source_locked(seat,device,true))))r=ENOSPC;
	else{
		window_seat_gesture_expire_locked(seat,&batch);
		window_seat_validate_targets_locked(seat,device,input,&batch);
		switch(input->type){
			case EV_SYN:
				if(input->code==SYN_DROPPED)window_seat_source_reset_locked(seat,source,input,&batch);
				else if(input->code==SYN_REPORT){
					window_seat_dial_flush_locked(seat,source,&batch);
					if(source->direct)window_seat_touch_flush_locked(seat,source,&batch);
					else r=window_seat_pointer_flush_locked(seat,source,&batch);
					if(!r&&source->gamepad)
						window_seat_gamepad_event_locked(seat,source,input,&batch);
					if(source->stylus)
						window_seat_stylus_flush_locked(seat,source,&batch);
				}
			break;
			case EV_KEY:r=window_seat_route_key_locked(seat,source,input,&batch);break;
			case EV_REL:window_seat_route_rel_locked(source,input);break;
			case EV_ABS:r=window_seat_route_abs_locked(seat,source,input,&batch);break;
		}
	}
	window_seat_batch_arm_locked(seat,&batch);
	if(seat->leds_pending){
		leds=true,locks=seat->locks;
		seat->leds_pending=false;
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
	if(leds)window_input_set_leds(locks);
	if(!r&&batch.overflow)r=EOVERFLOW;
	return r;
}

int window_seat_remove_input(window_seat*seat,input_dev*device){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	window_seat_source*source;
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor||!device))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else if(!(source=window_seat_find_source_locked(seat,device,false)))r=ENOENT;
	else{
		window_seat_validate_targets_locked(seat,device,NULL,&batch);
		window_seat_source_reset_locked(seat,source,NULL,&batch);
		(void)window_seat_unassign_input_locked(seat,device);
		memzero(source,sizeof(*source));
		seat->input_count--;
	}
	window_seat_batch_arm_locked(seat,&batch);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
	if(!r&&batch.overflow)r=EOVERFLOW;
	return r;
}

int window_seat_depart_pointer(
	window_seat*seat,input_dev*device,const input_event_data*input
){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)||seat->stopping))r=ENODEV;
	else{
		window_seat_validate_targets_locked(seat,device,input,&batch);
		window_seat_pointer_cancel_locked(seat,device,input,&batch);
		window_seat_pointer_leave_locked(seat,device,input,&batch);
	}
	window_seat_batch_arm_locked(seat,&batch);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
	if(!r&&batch.overflow)r=EOVERFLOW;
	return r;
}

int window_seat_shutdown(window_seat*seat){
	window_compositor*compositor=seat?seat->compositor:NULL;
	window_seat_batch batch={.seat=seat};
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_seat_valid_locked(seat)))r=ENODEV;
	else if(!seat->stopping){
		seat->stopping=true;
		window_seat_focus_locked(seat,NULL,NULL,NULL,&batch);
		window_seat_pointer_cancel_locked(seat,NULL,NULL,&batch);
		window_seat_pointer_leave_locked(seat,NULL,NULL,&batch);
		for(size_t index=0;index<seat->source_capacity;index++){
			window_seat_source*source=&seat->sources[index];
			if(!source->used)continue;
			window_seat_source_reset_locked(seat,source,NULL,&batch);
			(void)window_seat_unassign_input_locked(seat,source->device);
			memzero(source,sizeof(*source));
		}
		seat->active_touches=0;
		seat->input_count=0;
		seat->ime_source_count=0;
	}
	window_seat_batch_arm_locked(seat,&batch);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_seat_dispatch(seat,&batch);
	if(!r&&batch.overflow)r=EOVERFLOW;
	return r;
}
