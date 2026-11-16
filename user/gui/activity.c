/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/activity.h>
#include<linux/input-event-codes.h>

bool gui_window_event_is_activity(const struct window_event*event){
	if(!event)return false;
	switch(event->type){
	case WINDOW_EVENT_KEYBOARD_KEY:
		return event->input.input_value==1||event->input.input_value==2;
	case WINDOW_EVENT_DEVICE_INPUT:
	case WINDOW_EVENT_GAMEPAD:
		return event->input.input_type==EV_ABS||
			(event->input.input_type==EV_KEY&&
				(event->input.input_value==1||event->input.input_value==2));
	case WINDOW_EVENT_POINTER_MOTION:
	case WINDOW_EVENT_POINTER_BUTTON:
	case WINDOW_EVENT_POINTER_AXIS:
	case WINDOW_EVENT_TOUCH_DOWN:
	case WINDOW_EVENT_TOUCH_MOTION:
	case WINDOW_EVENT_TOUCH_UP:
	case WINDOW_EVENT_STYLUS_DOWN:
	case WINDOW_EVENT_STYLUS_MOTION:
	case WINDOW_EVENT_STYLUS_UP:
	case WINDOW_EVENT_ACCESSIBILITY_ACTION:
		return true;
	case WINDOW_EVENT_ROTARY:
		return event->input.input_value!=0;
	default:return false;
	}
}

uint64_t gui_window_event_activity_ms(const struct window_event*event){
	if(!gui_window_event_is_activity(event)||
		event->type==WINDOW_EVENT_ACCESSIBILITY_ACTION)return 0;
	if(WINDOW_EVENT_IS_STYLUS(event->type))return event->stylus.timestamp_ms;
	return event->input.timestamp_ms;
}

uint64_t gui_activity_merge(uint64_t current_ms,uint64_t candidate_ms){
	return candidate_ms>current_ms?candidate_ms:current_ms;
}

bool gui_activity_expired(
	uint64_t now_ms,uint64_t activity_ms,uint64_t timeout_ms
){
	return timeout_ms&&now_ms>=activity_ms&&now_ms-activity_ms>=timeout_ms;
}
