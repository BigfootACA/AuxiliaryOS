/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-touchpad-scroll-test"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/tests/selftest.h>
#include"../../video/window/seat-private.h"

static unsigned window_touchpad_scroll_failures;

static void window_touchpad_scroll_event(
	window_seat*seat,const window_seat_event*event,void*data
){
	(void)seat;
	(void)event;
	(void)data;
}

static void window_touchpad_scroll_check(bool valid,const char*message){
	if(valid)return;
	window_touchpad_scroll_failures++;
	log_error("FAIL: %s",message);
}

static int window_touchpad_scroll_abs(
	window_seat_source*source,unsigned code,int value
){
	input_event_data event={.type=EV_ABS,.code=(uint16_t)code,.value=value};
	return window_seat_touchpad_route_abs(source,&event);
}

static int window_touchpad_scroll_contact(
	window_seat_source*source,unsigned slot,int tracking_id,int x,int y
){
	int r;
	if((r=window_touchpad_scroll_abs(source,ABS_MT_SLOT,(int)slot))!=0)return r;
	if((r=window_touchpad_scroll_abs(source,ABS_MT_TRACKING_ID,tracking_id))!=0)return r;
	if(tracking_id<0)return 0;
	if((r=window_touchpad_scroll_abs(source,ABS_MT_POSITION_X,x))!=0)return r;
	return window_touchpad_scroll_abs(source,ABS_MT_POSITION_Y,y);
}

static int window_touchpad_scroll_route(
	window_seat*seat,input_dev*device,unsigned type,unsigned code,int value
){
	input_event_data event={
		.type=(uint16_t)type,
		.code=(uint16_t)code,
		.value=value,
	};
	return window_seat_route_input(seat,device,&event);
}

static int window_touchpad_scroll_selftest(void){
	input_dev touchpad={.kind=INPUT_DEVICE_TOUCHPAD};
	input_dev routed={.kind=INPUT_DEVICE_TOUCHPAD};
	window_seat_source source={.device=&touchpad,.touchpad_multitouch=true};
	window_compositor compositor={0};
	window_seat*seat=NULL;
	window_seat_touchpad_motion motion={0};
	bool suppress;
	int r;

	window_touchpad_scroll_failures=0;
	touchpad.absinfo[ABS_MT_POSITION_X]=(input_absinfo){.minimum=0,.maximum=1000,.resolution=10};
	touchpad.absinfo[ABS_MT_POSITION_Y]=(input_absinfo){.minimum=0,.maximum=1000,.resolution=10};
	window_seat_touchpad_reset(&source);
	r=window_touchpad_scroll_contact(&source,0,10,100,100);
	if(!r)r=window_touchpad_scroll_contact(&source,1,11,200,200);
	suppress=window_seat_touchpad_frame(&source,1001,1001,&motion);
	window_touchpad_scroll_check(
		r==0&&suppress&&!motion.vertical.value&&!motion.horizontal.value&&!motion.dx&&!motion.dy,
		"the first two-contact frame establishes a scroll baseline"
	);
	r=window_touchpad_scroll_contact(&source,0,10,140,180);
	if(!r)r=window_touchpad_scroll_contact(&source,1,11,240,280);
	suppress=window_seat_touchpad_frame(&source,1001,1001,&motion);
	window_touchpad_scroll_check(
		r==0&&suppress&&motion.vertical.type==EV_REL&&motion.vertical.code==REL_WHEEL_HI_RES&&motion.vertical.value==-120&&
		motion.horizontal.type==EV_REL&&motion.horizontal.code==REL_HWHEEL_HI_RES&&motion.horizontal.value==60,
		"two-contact centroid motion produces vertical and horizontal high-resolution scrolling"
	);
	r=window_touchpad_scroll_contact(&source,1,-1,0,0);
	suppress=window_seat_touchpad_frame(&source,1001,1001,&motion);
	window_touchpad_scroll_check(
		r==0&&suppress&&!motion.vertical.value&&!motion.horizontal.value&&!motion.dx&&!motion.dy,
		"lifting one finger suppresses the transition frame without emitting stale motion"
	);
	r=window_touchpad_scroll_contact(&source,0,10,180,220);
	window_touchpad_scroll_check(
		r==0&&window_seat_touchpad_frame(&source,1001,1001,&motion)&&
		motion.dx==40&&motion.dy==40&&motion.pointer.type==EV_REL&&motion.pointer.code==REL_Y,
		"single-contact motion resumes as relative pointer movement without an absolute jump"
	);
	r=window_touchpad_scroll_contact(&source,1,11,240,280);
	if(!r)r=window_touchpad_scroll_contact(&source,2,12,340,380);
	suppress=window_seat_touchpad_frame(&source,1001,1001,&motion);
	window_touchpad_scroll_check(
		r==0&&suppress&&!motion.vertical.value&&!motion.horizontal.value&&!motion.dx&&!motion.dy,
		"three-contact frames remain isolated from pointer motion without becoming scroll gestures"
	);
	r=window_touchpad_scroll_contact(&source,2,-1,0,0);
	suppress=window_seat_touchpad_frame(&source,1001,1001,&motion);
	window_touchpad_scroll_check(
		r==0&&suppress&&!motion.vertical.value&&!motion.horizontal.value&&!motion.dx&&!motion.dy,
		"returning from three contacts to two establishes a fresh scroll baseline"
	);
	window_seat_touchpad_reset(&source);
	window_touchpad_scroll_check(
		!source.touchpad_scroll_active&&!source.touches[0].active&&!source.touches[1].active&&
		source.touches[0].tracking_id==-1&&source.touches[1].tracking_id==-1,
		"touchpad reset clears gesture and contact state after a dropped frame"
	);
	window_touchpad_scroll_check(
		window_touchpad_scroll_abs(&source,ABS_MT_SLOT,INPUT_MT_MAX_SLOTS)==ERANGE,
		"an out-of-range multitouch slot is rejected"
	);
	window_touchpad_scroll_check(
		window_touchpad_scroll_abs(&source,ABS_PRESSURE,1)==ENOENT,
		"unrelated absolute axes remain available to the normal pointer path"
	);
	spinlock_init(&compositor.lock);
	compositor.registered=true;
	r=input_set_abs_params(&routed,ABS_MT_SLOT,0,1,0,0,0);
	if(!r)r=input_set_abs_params(&routed,ABS_MT_TRACKING_ID,-1,65535,0,0,0);
	if(!r)r=input_set_abs_params(&routed,ABS_MT_POSITION_X,0,1000,0,0,10);
	if(!r)r=input_set_abs_params(&routed,ABS_MT_POSITION_Y,0,1000,0,0,10);
	if(!r)r=window_seat_create(&compositor,window_touchpad_scroll_event,NULL,&seat);
	if(!r)r=window_seat_add_input(seat,&routed);
	if(!r)r=window_touchpad_scroll_route(seat,&routed,EV_ABS,ABS_MT_SLOT,0);
	if(!r)r=window_touchpad_scroll_route(seat,&routed,EV_ABS,ABS_MT_TRACKING_ID,20);
	if(!r)r=window_touchpad_scroll_route(seat,&routed,EV_ABS,ABS_MT_POSITION_X,300);
	if(!r)r=window_touchpad_scroll_route(seat,&routed,EV_ABS,ABS_MT_POSITION_Y,400);
	window_touchpad_scroll_check(
		r==0&&seat&&seat->sources[0].touchpad_multitouch&&seat->sources[0].touches[0].active,
		"the seat classifies and tracks a pointer-class multitouch touchpad"
	);
	if(!r)r=window_touchpad_scroll_route(seat,&routed,EV_SYN,SYN_DROPPED,0);
	window_touchpad_scroll_check(
		r==0&&seat&&!seat->sources[0].touches[0].active&&
		seat->sources[0].touches[0].tracking_id==-1&&!seat->sources[0].touchpad_scroll_active,
		"SYN_DROPPED clears touchpad contacts through the real seat route"
	);
	if(seat)window_touchpad_scroll_check(
		window_seat_destroy(seat)==0,
		"the touchpad integration test seat is released"
	);
	return window_touchpad_scroll_failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	window_touchpad_scroll,"window-touchpad-scroll","window touchpad scrolling self test",
	window_touchpad_scroll_selftest,SELFTEST_DEFAULT
);
