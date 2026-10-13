/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-pointer-buttons-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/tests/selftest.h>
#include"../../video/window/seat-private.h"

static unsigned window_pointer_buttons_failures;

static void window_pointer_buttons_event(
	window_seat*seat,const window_seat_event*event,void*data
){
	(void)seat;
	(void)event;
	(void)data;
}

static void window_pointer_buttons_check(bool valid,const char*message){
	if(valid)return;
	window_pointer_buttons_failures++;
	log_error("FAIL: %s",message);
}

static int window_pointer_buttons_selftest(void){
	window_compositor compositor={0};
	input_dev*mouse;
	input_event_data input={.type=EV_KEY,.code=BTN_TASK,.value=1};
	window_seat*seat=NULL;
	bool added=false;
	int r;

	window_pointer_buttons_failures=0;
	mouse=zalloc(sizeof(*mouse));
	window_pointer_buttons_check(mouse!=NULL,"pointer-button input fixture allocation succeeds");
	if(!mouse)return ENOMEM;
	mouse->name="window-pointer-buttons";
	mouse->kind=INPUT_DEVICE_MOUSE;
	mouse->properties=INPUT_PROP_POINTER;
	spinlock_init(&compositor.lock);
	compositor.registered=true;
	r=window_seat_create(&compositor,window_pointer_buttons_event,NULL,&seat);
	window_pointer_buttons_check(r==0&&seat,"seat creation succeeds for pointer-button testing");
	if(r||!seat){free(mouse);return EIO;}
	r=input_set_capability(mouse,EV_KEY,BTN_TASK);
	window_pointer_buttons_check(
		r==0&&input_test_capability(mouse,EV_KEY,BTN_TASK),
		"the input core exposes the eighth standard mouse button"
	);
	if(!r){
		r=window_seat_add_input(seat,mouse);
		added=!r;
		window_pointer_buttons_check(!r,"the pointer source attaches to the seat");
	}
	if(added){
		r=window_seat_route_input(seat,mouse,&input);
		window_pointer_buttons_check(
			r==0&&seat->sources[0].button_count==1U&&seat->sources[0].buttons[0].code==BTN_TASK,
			"the seat retains an eighth-button press in its input frame"
		);
		input.value=0;
		r=window_seat_route_input(seat,mouse,&input);
		window_pointer_buttons_check(
			r==0&&seat->sources[0].button_count==2U&&seat->sources[0].buttons[1].code==BTN_TASK,
			"the seat retains an eighth-button release in order"
		);
		input=(input_event_data){.type=EV_SYN,.code=SYN_DROPPED};
		r=window_seat_route_input(seat,mouse,&input);
		window_pointer_buttons_check(
			r==0&&!seat->sources[0].button_count,
			"SYN_DROPPED clears pending extended pointer buttons"
		);
		window_pointer_buttons_check(
			window_seat_remove_input(seat,mouse)==0,
			"the extended-button source detaches cleanly"
		);
	}
	window_pointer_buttons_check(window_seat_destroy(seat)==0,"the pointer-button test seat is released");
	free(mouse);
	return window_pointer_buttons_failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	window_pointer_buttons,"window-pointer-buttons","window standard pointer button self test",
	window_pointer_buttons_selftest,SELFTEST_DEFAULT
);
