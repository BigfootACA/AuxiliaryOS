/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A gamepad (docs/design/uart-gamepad-mcu.md section 7) is a key source for
 * the window layer and the seat: its sticks are absolute axes, and they never
 * move the pointer.
 */

#define TAG "window-gamepad-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<sys/window.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/interaction/input/input.h>
#include<kernel/tests/selftest.h>
#include<kernel/video/seat.h>
#include"../../video/window/seat-private.h"

static unsigned passed,failed;

static bool check(bool ok,const char*name){
	if(ok){passed++;log_info("PASS: %s",name);}
	else{failed++;log_error("FAIL: %s",name);}
	return ok;
}

static void seat_event(window_seat*seat,const window_seat_event*event,void*data){
	(void)seat;(void)event;(void)data;
}

static const uint16_t pad_buttons[]={
	BTN_EAST,BTN_SOUTH,BTN_WEST,BTN_NORTH,BTN_DPAD_RIGHT,BTN_DPAD_LEFT,BTN_DPAD_DOWN,BTN_DPAD_UP,
	KEY_BACK,BTN_MODE,BTN_THUMBR,BTN_THUMBL,BTN_START,BTN_SELECT,BTN_TR,BTN_TL,
};
static const uint16_t pad_axes[]={ABS_X,ABS_Y,ABS_RX,ABS_RY,ABS_Z,ABS_RZ};

static int run_tests(void){
	window_compositor compositor={0};
	window_seat*seat=NULL;
	bool pointer=true,keyboard=false;
	int r;
	passed=failed=0;

	/* The public kind mirrors the input kind, and the codes are the standard ones. */
	check(INPUT_DEVICE_GAMEPAD==WINDOW_INPUT_SOURCE_GAMEPAD&&WINDOW_INPUT_SOURCE_GAMEPAD==8U,
		"WINDOW_INPUT_SOURCE_GAMEPAD (8) mirrors INPUT_DEVICE_GAMEPAD");
	check(BTN_SOUTH==0x130&&BTN_EAST==0x131&&BTN_NORTH==0x133&&BTN_WEST==0x134&&BTN_TL==0x136&&
		BTN_TR==0x137&&BTN_SELECT==0x13a&&BTN_START==0x13b&&BTN_MODE==0x13c&&BTN_THUMBL==0x13d&&
		BTN_THUMBR==0x13e&&BTN_DPAD_UP==0x220&&BTN_DPAD_DOWN==0x221&&BTN_DPAD_LEFT==0x222&&
		BTN_DPAD_RIGHT==0x223,"the gamepad button codes are the standard ones");
	check(ABS_Z==0x02&&ABS_RX==0x03&&ABS_RY==0x04&&ABS_RZ==0x05,"the gamepad axis codes are the standard ones");

	input_dev*pad=zalloc(sizeof(*pad));
	if(!check(pad!=NULL,"allocate a gamepad"))return ENOMEM;
	pad->name="window-gamepad";
	pad->kind=INPUT_DEVICE_GAMEPAD;
	r=0;
	for(size_t i=0;i<ARRAY_SIZE(pad_buttons)&&!r;i++)r=input_set_capability(pad,EV_KEY,pad_buttons[i]);
	for(size_t i=0;i<ARRAY_SIZE(pad_axes)&&!r;i++)r=input_set_capability(pad,EV_ABS,pad_axes[i]);
	if(!check(!r,"the gamepad has its buttons and its six axes")){free(pad);return EIO;}

	/* The window layer's input source: a key source, never a pointer. */
	check(!window_input_test_classify(pad,&pointer,&keyboard)&&!pointer&&keyboard,
		"the window layer takes a gamepad as a key source, never a pointer");

	/* The seat: stick motion leaves the pointer where it is. */
	spinlock_init(&compositor.lock);
	compositor.registered=true;
	r=window_seat_create(&compositor,seat_event,NULL,&seat);
	if(!check(!r&&seat,"create a seat"))goto out;
	if(!check(!window_seat_add_input(seat,pad),"the gamepad attaches to the seat"))goto destroy;
	window_seat_source*source=&seat->sources[0];
	input_event_data input={.type=EV_ABS,.code=ABS_X,.value=4000};
	check(!window_seat_route_input(seat,pad,&input),"route a left stick X motion");
	input=(input_event_data){.type=EV_ABS,.code=ABS_Y,.value=100};
	check(!window_seat_route_input(seat,pad,&input),"route a left stick Y motion");
	check(!source->pointer_changed&&!source->absolute_x_changed&&!source->absolute_y_changed,
		"stick motion never becomes pointer motion");
	input=(input_event_data){.type=EV_KEY,.code=BTN_SOUTH,.value=1};
	check(!window_seat_route_input(seat,pad,&input)&&!source->button_count,
		"a face button is a key, never a pointer button");
	input=(input_event_data){.type=EV_KEY,.code=BTN_SOUTH,.value=0};
	(void)window_seat_route_input(seat,pad,&input);
	check(!window_seat_remove_input(seat,pad),"the gamepad detaches");
destroy:
	check(!window_seat_destroy(seat),"release the seat");
out:
	free(pad);
	log_info("window gamepad self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(window_gamepad,"window-gamepad","a gamepad is a key source",run_tests,SELFTEST_DEFAULT);
