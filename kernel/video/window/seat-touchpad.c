/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Pointer-class multitouch touchpad gesture translation.
 */

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<string.h>
#include<kernel/interaction/input/input.h>
#include"seat-private.h"

/* Finger travel per wheel notch; content then keeps up with the pointer moving as far. */
#define WINDOW_SEAT_TOUCHPAD_SCROLL_MM 2
#define WINDOW_SEAT_TOUCHPAD_RANGE_STEPS 20
#define WINDOW_SEAT_WHEEL_HI_RES_UNITS 120
/* A tap lifts every finger within this time, none having moved further. */
#define WINDOW_SEAT_TOUCHPAD_TAP_MS 200U
#define WINDOW_SEAT_TOUCHPAD_TAP_MM 2
#define WINDOW_SEAT_TOUCHPAD_TAP_RANGE_STEPS 50

static void window_seat_touchpad_scroll_reset(window_seat_source*source){
	source->touchpad_sum_x=0;
	source->touchpad_sum_y=0;
	source->touchpad_remainder_x=0;
	source->touchpad_remainder_y=0;
	source->touchpad_scroll_mask=0;
	source->touchpad_scroll_active=false;
}

static void window_seat_touchpad_pointer_reset(window_seat_source*source){
	source->touchpad_pointer_x=0;
	source->touchpad_pointer_y=0;
	source->touchpad_pointer_mask=0;
	source->touchpad_pointer_active=false;
}

static void window_seat_touchpad_gesture_reset(window_seat_source*source){
	window_seat_touchpad_pointer_reset(source);
	window_seat_touchpad_scroll_reset(source);
}

static bool window_seat_touchpad_tap_moved(input_dev*device,unsigned axis,int64_t delta){
	const input_absinfo*info=&device->absinfo[axis];
	int64_t limit;
	if(info->resolution>0)limit=(int64_t)info->resolution*WINDOW_SEAT_TOUCHPAD_TAP_MM;
	else limit=MAX(((int64_t)info->maximum-info->minimum)/WINDOW_SEAT_TOUCHPAD_TAP_RANGE_STEPS,1);
	return (delta<0?-delta:delta)>limit;
}

/*
 * One, two or three fingers tapping click the left, right or middle button.
 * A pressed button pad, a long touch or a moving contact makes it no tap.
 */
static void window_seat_touchpad_tap(
	window_seat_source*source,unsigned active,window_seat_touchpad_motion*motion
){
	static const uint16_t buttons[]={BTN_LEFT,BTN_RIGHT,BTN_MIDDLE};
	uint64_t now=source->touchpad_change.timestamp_ms;
	if(!active){
		if(source->touchpad_tap_tracking&&source->touchpad_tap_possible&&
			now-source->touchpad_tap_start_ms<=WINDOW_SEAT_TOUCHPAD_TAP_MS&&
			source->touchpad_tap_fingers>=1U&&source->touchpad_tap_fingers<=ARRAY_SIZE(buttons)){
			motion->tap=source->touchpad_change;
			motion->tap.type=EV_KEY;
			motion->tap.code=buttons[source->touchpad_tap_fingers-1U];
			motion->tap.value=1;
		}
		source->touchpad_tap_tracking=false;
		return;
	}
	if(!source->touchpad_tap_tracking){
		source->touchpad_tap_tracking=true;
		source->touchpad_tap_possible=true;
		source->touchpad_tap_start_ms=now;
		source->touchpad_tap_fingers=0;
		source->touchpad_tap_seen=0;
	}
	source->touchpad_tap_fingers=MAX(source->touchpad_tap_fingers,active);
	if(source->pressed_buttons||now-source->touchpad_tap_start_ms>WINDOW_SEAT_TOUCHPAD_TAP_MS)
		source->touchpad_tap_possible=false;
	for(unsigned slot=0;slot<ARRAY_SIZE(source->touches);slot++){
		window_seat_touch*touch=&source->touches[slot];
		uint32_t bit=(uint32_t)BIT(slot);
		if(!touch->active||!touch->x_valid||!touch->y_valid)continue;
		if(!(source->touchpad_tap_seen&bit)){
			source->touchpad_tap_seen|=bit;
			source->touchpad_tap_x[slot]=touch->global_x;
			source->touchpad_tap_y[slot]=touch->global_y;
		}else if(
			window_seat_touchpad_tap_moved(source->device,ABS_MT_POSITION_X,touch->global_x-source->touchpad_tap_x[slot])||
			window_seat_touchpad_tap_moved(source->device,ABS_MT_POSITION_Y,touch->global_y-source->touchpad_tap_y[slot])
		)source->touchpad_tap_possible=false;
	}
}

void window_seat_touchpad_reset(window_seat_source*source){
	if(!source)return;
	for(unsigned slot=0;slot<ARRAY_SIZE(source->touches);slot++){
		memzero(&source->touches[slot],sizeof(source->touches[slot]));
		source->touches[slot].tracking_id=-1;
		source->touches[slot].target_id=WINDOW_SEAT_TARGET_NONE;
	}
	memzero(&source->touchpad_change,sizeof(source->touchpad_change));
	source->touchpad_boundary_x=0;
	source->touchpad_boundary_y=0;
	source->touchpad_boundary_valid=false;
	source->touchpad_tap_tracking=false;
	window_seat_touchpad_gesture_reset(source);
}

int window_seat_touchpad_route_abs(
	window_seat_source*source,const input_event_data*input
){
	window_seat_touch*touch;
	if(unlikely(!source||!input))return EINVAL;
	if(!source->touchpad_multitouch||input->type!=EV_ABS)return ENOENT;
	if(input->code==ABS_MT_SLOT){
		if(input->value<0||input->value>=(int)ARRAY_SIZE(source->touches))return ERANGE;
		source->current_slot=(unsigned)input->value;
		source->touchpad_change=*input;
		return 0;
	}
	touch=&source->touches[source->current_slot];
	if(input->code==ABS_MT_TRACKING_ID){
		if(input->value<0){
			memzero(touch,sizeof(*touch));
			touch->tracking_id=-1;
			touch->target_id=WINDOW_SEAT_TARGET_NONE;
		}else if(!touch->active||touch->tracking_id!=input->value){
			memzero(touch,sizeof(*touch));
			touch->active=true;
			touch->tracking_id=input->value;
			touch->target_id=WINDOW_SEAT_TARGET_NONE;
		}
	}else if(input->code==ABS_MT_POSITION_X){
		touch->global_x=input->value;
		touch->x_valid=true;
	}else if(input->code==ABS_MT_POSITION_Y){
		touch->global_y=input->value;
		touch->y_valid=true;
	}else return ENOENT;
	touch->change=*input;
	source->touchpad_change=*input;
	return 0;
}

static int window_seat_touchpad_axis_value(
	const input_absinfo*info,int64_t delta_sum,int64_t*remainder,bool invert
){
	int64_t denominator,numerator,range,value;
	if(info->resolution>0)
		denominator=(int64_t)info->resolution*WINDOW_SEAT_TOUCHPAD_SCROLL_MM*2;
	else{
		range=(int64_t)info->maximum-info->minimum;
		if(range<=0){
			*remainder=0;
			return 0;
		}
		denominator=MAX(range/WINDOW_SEAT_TOUCHPAD_RANGE_STEPS,1);
		denominator*=2;
	}
	numerator=delta_sum*WINDOW_SEAT_WHEEL_HI_RES_UNITS+*remainder;
	value=numerator/denominator;
	*remainder=numerator%denominator;
	if(invert)value=-value;
	return (int)MIN(MAX(value,(int64_t)INT_MIN),(int64_t)INT_MAX);
}

static int window_seat_touchpad_event_value(int64_t value){
	return (int)MIN(MAX(value,(int64_t)INT_MIN),(int64_t)INT_MAX);
}

bool window_seat_touchpad_frame(
	window_seat_source*source,size_t width,size_t height,
	window_seat_touchpad_motion*motion
){
	uint32_t mask=0;
	unsigned active=0,ready=0;
	int64_t sum_x=0,sum_y=0;
	window_seat_touch*single=NULL;
	bool transitioning;
	if(unlikely(!source||!source->device||!motion||!width||!height))return false;
	memzero(motion,sizeof(*motion));
	if(!source->touchpad_multitouch)return false;
	for(unsigned slot=0;slot<ARRAY_SIZE(source->touches);slot++){
		window_seat_touch*touch=&source->touches[slot];
		if(!touch->active)continue;
		active++;
		if(!touch->x_valid||!touch->y_valid)continue;
		ready++;
		mask|=(uint32_t)BIT(slot);
		sum_x+=touch->global_x;
		sum_y+=touch->global_y;
		single=touch;
	}
	window_seat_touchpad_tap(source,active,motion);
	if(active==1U&&ready==1U){
		int64_t x=window_seat_map_axis(source->device,ABS_MT_POSITION_X,(int)single->global_x,width);
		int64_t y=window_seat_map_axis(source->device,ABS_MT_POSITION_Y,(int)single->global_y,height);
		transitioning=source->touchpad_scroll_active;
		window_seat_touchpad_scroll_reset(source);
		if(!source->touchpad_pointer_active||source->touchpad_pointer_mask!=mask||transitioning){
			window_seat_touchpad_pointer_reset(source);
			source->touchpad_pointer_active=true;
			source->touchpad_pointer_mask=mask;
			source->touchpad_pointer_x=x;
			source->touchpad_pointer_y=y;
			return true;
		}
		motion->dx=x-source->touchpad_pointer_x;
		motion->dy=y-source->touchpad_pointer_y;
		motion->pointer=source->touchpad_change;
		motion->pointer.type=EV_REL;
		if(source->touchpad_change.code==ABS_MT_POSITION_X){
			motion->pointer.code=REL_X;
			motion->pointer.value=window_seat_touchpad_event_value(motion->dx);
		}else{
			motion->pointer.code=REL_Y;
			motion->pointer.value=window_seat_touchpad_event_value(motion->dy);
		}
		source->touchpad_pointer_x=x;
		source->touchpad_pointer_y=y;
		return true;
	}
	if(active<2U||ready!=active){
		transitioning=source->touchpad_pointer_active||source->touchpad_scroll_active||active>0U;
		window_seat_touchpad_gesture_reset(source);
		if(active==1U)source->touchpad_pointer_active=true;
		else if(active>=2U)source->touchpad_scroll_active=true;
		return transitioning;
	}
	window_seat_touchpad_pointer_reset(source);
	if(active!=2U){
		window_seat_touchpad_scroll_reset(source);
		source->touchpad_scroll_active=true;
		return true;
	}
	if(!source->touchpad_scroll_active||source->touchpad_scroll_mask!=mask){
		window_seat_touchpad_scroll_reset(source);
		source->touchpad_scroll_active=true;
		source->touchpad_scroll_mask=mask;
		source->touchpad_sum_x=sum_x;
		source->touchpad_sum_y=sum_y;
		return true;
	}
	motion->vertical=source->touchpad_change;
	motion->vertical.type=EV_REL;
	motion->vertical.code=REL_WHEEL_HI_RES;
	/* Content follows the fingers, as on a touchscreen: fingers moving down scroll up. */
	motion->vertical.value=window_seat_touchpad_axis_value(
		&source->device->absinfo[ABS_MT_POSITION_Y],
		sum_y-source->touchpad_sum_y,&source->touchpad_remainder_y,false
	);
	motion->horizontal=source->touchpad_change;
	motion->horizontal.type=EV_REL;
	motion->horizontal.code=REL_HWHEEL_HI_RES;
	motion->horizontal.value=window_seat_touchpad_axis_value(
		&source->device->absinfo[ABS_MT_POSITION_X],
		sum_x-source->touchpad_sum_x,&source->touchpad_remainder_x,true
	);
	source->touchpad_sum_x=sum_x;
	source->touchpad_sum_y=sum_y;
	return true;
}
