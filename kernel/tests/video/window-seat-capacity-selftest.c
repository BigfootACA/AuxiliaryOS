/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-seat-capacity-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/tests/selftest.h>
#include"../../video/window/seat-private.h"

#define WINDOW_SEAT_CAPACITY_TEST_INPUTS 64U

static input_dev window_seat_capacity_devices[WINDOW_SEAT_CAPACITY_TEST_INPUTS];
static unsigned window_seat_capacity_failures;

static void window_seat_capacity_event(
	window_seat*seat,const window_seat_event*event,void*data
){
	(void)seat;
	(void)event;
	(void)data;
}

static void window_seat_capacity_check(bool valid,const char*message){
	if(valid)return;
	window_seat_capacity_failures++;
	log_error("FAIL: %s",message);
}

static int window_seat_capacity_selftest(void){
	window_compositor compositor={0};
	window_seat_state state={0};
	window_seat*seat=NULL;
	int r;

	window_seat_capacity_failures=0;
	memzero(window_seat_capacity_devices,sizeof(window_seat_capacity_devices));
	spinlock_init(&compositor.lock);
	compositor.registered=true;
	r=window_seat_create(
		&compositor,window_seat_capacity_event,NULL,&seat
	);
	window_seat_capacity_check(r==0&&seat,"seat creation succeeds for capacity testing");
	if(r||!seat)return EIO;
	for(unsigned index=0;index<ARRAY_SIZE(window_seat_capacity_devices);index++){
		window_seat_capacity_devices[index].kind=INPUT_DEVICE_BUTTONS;
		r=window_seat_add_input(seat,&window_seat_capacity_devices[index]);
		window_seat_capacity_check(r==0,"seat grows beyond its initial input capacity");
		if(r)break;
	}
	window_seat_capacity_check(
		window_seat_get_state(seat,&state)==0&&
		state.input_count==ARRAY_SIZE(window_seat_capacity_devices),
		"seat reports every dynamically registered input source"
	);
	window_seat_capacity_check(
		window_seat_add_input(seat,&window_seat_capacity_devices[0])==0&&
		window_seat_get_state(seat,&state)==0&&
		state.input_count==ARRAY_SIZE(window_seat_capacity_devices),
		"adding an existing source is idempotent"
	);
	for(unsigned index=0;index<ARRAY_SIZE(window_seat_capacity_devices);index+=2U)
		window_seat_capacity_check(
			window_seat_remove_input(seat,&window_seat_capacity_devices[index])==0,
			"removing a source releases a dynamic seat slot"
		);
	window_seat_capacity_check(
		window_seat_get_state(seat,&state)==0&&
		state.input_count==ARRAY_SIZE(window_seat_capacity_devices)/2U,
		"seat input accounting follows dynamic removals"
	);
	for(unsigned index=0;index<ARRAY_SIZE(window_seat_capacity_devices);index+=2U)
		window_seat_capacity_check(
			window_seat_add_input(seat,&window_seat_capacity_devices[index])==0,
			"released dynamic seat slots can be reused"
		);
	window_seat_capacity_check(
		window_seat_get_state(seat,&state)==0&&
		state.input_count==ARRAY_SIZE(window_seat_capacity_devices),
		"seat recovers its full dynamic source set after reuse"
	);
	window_seat_capacity_check(window_seat_destroy(seat)==0,"dynamic seat storage is released on destroy");
	return window_seat_capacity_failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	window_seat_capacity,"window-seat-capacity","window seat dynamic input capacity self test",
	window_seat_capacity_selftest,SELFTEST_DEFAULT
);
