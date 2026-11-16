/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/activity.h>
#include<linux/input-event-codes.h>
#include<stdio.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void test_event_classification(void){
	struct window_event event={
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.input={.timestamp_ms=123,.input_value=1},
	};
	check(gui_window_event_is_activity(&event)&&
		gui_window_event_activity_ms(&event)==123,
		"key presses retain their monotonic input timestamp");
	event.input.input_value=2;
	check(gui_window_event_is_activity(&event),"key repeats count as activity");
	event.input.input_value=0;
	check(!gui_window_event_is_activity(&event),"key releases do not extend idle time");
	event.type=WINDOW_EVENT_POINTER_MOTION;
	check(gui_window_event_is_activity(&event),"pointer motion counts as activity");
	event.type=WINDOW_EVENT_POINTER_BUTTON;
	check(gui_window_event_is_activity(&event),"pointer buttons count as activity");
	event.type=WINDOW_EVENT_POINTER_AXIS;
	check(gui_window_event_is_activity(&event),"pointer axes count as activity");
	event.type=WINDOW_EVENT_ROTARY;
	event.input.input_value=1;
	check(gui_window_event_is_activity(&event),"a rotary detent counts as activity");
	event.input.input_value=0;
	check(!gui_window_event_is_activity(&event),"an empty rotary report is not activity");
	event.type=WINDOW_EVENT_TOUCH_DOWN;
	check(gui_window_event_is_activity(&event),"touch down counts as activity");
	event.type=WINDOW_EVENT_TOUCH_MOTION;
	check(gui_window_event_is_activity(&event),"touch motion counts as activity");
	event.type=WINDOW_EVENT_TOUCH_UP;
	check(gui_window_event_is_activity(&event),"touch up counts as activity");
	event.type=WINDOW_EVENT_STYLUS_DOWN;
	event.stylus.timestamp_ms=1200;
	check(gui_window_event_is_activity(&event)&&
		gui_window_event_activity_ms(&event)==1200,
		"stylus input counts as activity with its own timestamp");
	event.type=WINDOW_EVENT_ACCESSIBILITY_ACTION;
	check(gui_window_event_is_activity(&event)&&
		gui_window_event_activity_ms(&event)==0,
		"accessibility actions use their receiver's monotonic clock");
	event=(struct window_event){
		.type=WINDOW_EVENT_DEVICE_INPUT,
		.input={.timestamp_ms=456,.source_kind=WINDOW_INPUT_SOURCE_GAMEPAD,
			.input_type=EV_KEY,.input_code=BTN_TL,.input_value=2},
	};
	check(gui_window_event_is_activity(&event)&&
		gui_window_event_activity_ms(&event)==456,
		"controller repeats keep their targeted input timestamp");
	event.input.input_type=EV_SYN;
	event.input.input_code=SYN_REPORT;
	event.input.input_value=0;
	check(!gui_window_event_is_activity(&event),
		"SYN_REPORT preserves packet order without extending idle time");
}

static void test_non_activity_events(void){
	static const uint32_t types[]={
		WINDOW_EVENT_KEYBOARD_FOCUS_IN,
		WINDOW_EVENT_KEYBOARD_FOCUS_OUT,
		WINDOW_EVENT_KEYBOARD_RESET,
		WINDOW_EVENT_POINTER_ENTER,
		WINDOW_EVENT_POINTER_LEAVE,
		WINDOW_EVENT_POINTER_CANCEL,
		WINDOW_EVENT_TOUCH_CANCEL,
		WINDOW_EVENT_MANAGER_CHANGED,
		WINDOW_EVENT_FRAME,
	};
	for(size_t index=0;index<sizeof(types)/sizeof(types[0]);index++){
		struct window_event event={.type=types[index]};
		check(!gui_window_event_is_activity(&event),
			"passive window events do not extend idle time");
	}
	check(!gui_window_event_is_activity(NULL),"a missing event is not activity");
}

static void test_activity_time(void){
	check(gui_activity_merge(100,90)==100,
		"activity timestamps never move backwards");
	check(gui_activity_merge(100,110)==110,
		"newer activity timestamps advance the idle origin");
	check(!gui_activity_expired(99,100,10),
		"a receiver timestamp newer than the loop sample cannot underflow");
	check(!gui_activity_expired(109,100,10),
		"activity remains live before its timeout");
	check(gui_activity_expired(110,100,10),
		"activity expires exactly at its timeout");
	check(!gui_activity_expired(1000,100,0),
		"a disabled timeout never expires");
}

int main(void){
	test_event_classification();
	test_non_activity_events();
	test_activity_time();
	if(failures){
		printf("GUI activity selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("GUI activity selftest: all checks passed");
	return 0;
}
