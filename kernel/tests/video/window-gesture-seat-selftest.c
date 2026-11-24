/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-gesture-seat-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<kernel/core/log.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/input/input.h>
#include<kernel/tests/selftest.h>
#include<kernel/video/window.h>
#include"../../video/window/seat-private.h"

#define WINDOW_GESTURE_WIDTH 800U
#define WINDOW_GESTURE_HEIGHT 600U
typedef struct window_gesture_state{
	display_device display;
	display_mode mode;
	size_t count;
	unsigned down;
	unsigned motion;
	unsigned up;
	unsigned cancel;
	unsigned begin;
	unsigned update;
	unsigned end;
	unsigned reset;
	uint64_t stream;
}window_gesture_state;

static unsigned window_gesture_failures;

static int window_gesture_flush(device*dev,const area*dirty){
	(void)dev;
	(void)dirty;
	return 0;
}

static const display_ops window_gesture_ops={.flush=window_gesture_flush};
static display_driver window_gesture_driver={
	.driver={
		.id="window-gesture-seat-selftest",
		.name="Window gesture seat self test",
		.type=DRIVER_DISPLAY,
	},
	.ops=&window_gesture_ops,
};

static void window_gesture_check(bool valid,const char*message){
	if(valid)return;
	window_gesture_failures++;
	log_error("FAIL: %s",message);
}

static void window_gesture_reset(window_gesture_state*state){
	state->count=0;
	state->down=0;
	state->motion=0;
	state->up=0;
	state->cancel=0;
	state->begin=0;
	state->update=0;
	state->end=0;
	state->reset=0;
	state->stream=0;
}

static void window_gesture_event(
	window_seat*seat,const window_seat_event*event,void*data
){
	window_gesture_state*state=data;
	(void)seat;
	if(!state||!event)return;
	state->count++;
	switch(event->type){
	case WINDOW_SEAT_EVENT_TOUCH_DOWN:state->down++;break;
	case WINDOW_SEAT_EVENT_TOUCH_MOTION:state->motion++;break;
	case WINDOW_SEAT_EVENT_TOUCH_UP:state->up++;break;
	case WINDOW_SEAT_EVENT_TOUCH_CANCEL:state->cancel++;break;
	case WINDOW_SEAT_EVENT_GESTURE:
		state->stream=event->gesture;
		switch(event->gesture_kind){
		case WINDOW_SEAT_GESTURE_BEGIN:state->begin++;break;
		case WINDOW_SEAT_GESTURE_UPDATE:state->update++;break;
		case WINDOW_SEAT_GESTURE_END:state->end++;break;
		case WINDOW_SEAT_GESTURE_RESET:state->reset++;break;
		}
		break;
	default:break;
	}
}

static int window_gesture_route(
	window_seat*seat,input_dev*device,unsigned type,unsigned code,int value
){
	input_event_data event={
		.timestamp_ms=1,
		.type=(uint16_t)type,
		.code=(uint16_t)code,
		.value=value,
	};
	return window_seat_route_input(seat,device,&event);
}

static int window_gesture_contact(
	window_seat*seat,input_dev*device,unsigned slot,int tracking,int x,int y
){
	int r;
	if((r=window_gesture_route(seat,device,EV_ABS,ABS_MT_SLOT,(int)slot))!=0)return r;
	if((r=window_gesture_route(seat,device,EV_ABS,ABS_MT_TRACKING_ID,tracking))!=0)return r;
	if((r=window_gesture_route(seat,device,EV_ABS,ABS_MT_POSITION_X,x))!=0)return r;
	if((r=window_gesture_route(seat,device,EV_ABS,ABS_MT_POSITION_Y,y))!=0)return r;
	return window_gesture_route(seat,device,EV_SYN,SYN_REPORT,0);
}

static int __attribute__((noinline)) window_gesture_selftest(void){
	static window_gesture_state state={
		.mode={
			.id=0,
			.width=WINDOW_GESTURE_WIDTH,
			.height=WINDOW_GESTURE_HEIGHT,
			.stride=WINDOW_GESTURE_WIDTH*4U,
			.buffer_length=WINDOW_GESTURE_WIDTH*WINDOW_GESTURE_HEIGHT*4U,
			.format=FORMAT_RGBA8888,
		},
	};
	static device dev={
		.driver=&window_gesture_driver.driver,
		.data=&state,
	};
	static window_config config={
		.id=1,
		.width=WINDOW_GESTURE_WIDTH,
		.height=WINDOW_GESTURE_HEIGHT,
		.format=FORMAT_RGBA8888,
		.opacity=255,
		.visible=true,
	};
	static window_seat_gesture_region region={.x=0,.y=0,.width=100,.height=WINDOW_GESTURE_HEIGHT};
	static int manager_a,manager_b;
	static window_seat_gesture_owner owner_a={.identity=&manager_a,.generation=1};
	static window_seat_gesture_owner owner_b={.identity=&manager_b,.generation=2};
	static input_dev touch={
		.name="window-gesture-touch",
		.kind=INPUT_DEVICE_TOUCHSCREEN,
		.properties=INPUT_PROP_DIRECT,
	};
	window_compositor*compositor=NULL;
	window_desktop*desktop=NULL;
	window_seat*seat=NULL;
	window*win=NULL;
	void*buffer=NULL;
	int r=0;

	window_gesture_failures=0;
	if(!(buffer=zalloc(state.mode.buffer_length)))return ENOMEM;
	if((r=display_device_init(
		&state.display,&dev,buffer,state.mode.buffer_length,&state.mode,1,0
	))!=0)goto out;
	if((r=window_compositor_create(&dev,&compositor))!=0)goto out;
	if((r=window_compositor_active_desktop(compositor,&desktop))!=0)goto out;
	if((r=window_create_on_desktop(desktop,&config,&win))!=0)goto out;
	if((r=window_compositor_commit(compositor))!=0)goto out;
	if((r=window_seat_create(compositor,window_gesture_event,&state,&seat))!=0)goto out;
	if((r=input_set_capability(&touch,EV_ABS,ABS_MT_SLOT))!=0)goto out;
	if((r=input_set_capability(&touch,EV_ABS,ABS_MT_TRACKING_ID))!=0)goto out;
	if((r=input_set_capability(&touch,EV_ABS,ABS_MT_POSITION_X))!=0)goto out;
	if((r=input_set_capability(&touch,EV_ABS,ABS_MT_POSITION_Y))!=0)goto out;
	if((r=input_set_abs_params(&touch,ABS_MT_SLOT,0,31,0,0,0))!=0)goto out;
	if((r=input_set_abs_params(&touch,ABS_MT_TRACKING_ID,0,65535,0,0,0))!=0)goto out;
	if((r=input_set_abs_params(&touch,ABS_MT_POSITION_X,0,WINDOW_GESTURE_WIDTH-1,0,0,0))!=0)goto out;
	if((r=input_set_abs_params(&touch,ABS_MT_POSITION_Y,0,WINDOW_GESTURE_HEIGHT-1,0,0,0))!=0)goto out;
	if((r=window_seat_add_input(seat,&touch))!=0)goto out;
	window_gesture_check(
		window_seat_set_gesture_regions(seat,&region,1,false,&owner_b)==EPERM,
		"an impostor manager cannot install a region"
	);
	if((r=window_seat_set_gesture_owner(seat,&owner_a))!=0)goto out;

	window_gesture_reset(&state);
	r=window_gesture_contact(seat,&touch,0,1,400,200);
	window_gesture_check(!r&&state.down==1&&!state.begin,"disabled gate passes a DOWN");
	r=window_gesture_contact(seat,&touch,0,-1,400,200);
	window_gesture_check(!r&&state.up==1&&!state.end,"disabled gate passes an UP");

	window_gesture_reset(&state);
	r=window_seat_set_gesture_regions(seat,&region,1,false,&owner_a);
	window_gesture_check(!r,"candidate regions install");
	r=window_gesture_contact(seat,&touch,0,2,20,200);
	window_gesture_check(!r&&state.begin==1&&state.down==0,"candidate holds DOWN for manager");
	r=window_gesture_contact(seat,&touch,0,-1,40,200);
	window_gesture_check(!r&&state.end==1&&state.up==0,"candidate holds UP for manager");
	window_gesture_check(
		!window_seat_resolve_gesture(seat,state.stream,true,&owner_a)&&!state.up&&
		!state.down,"claim drops the retained prefix without replay"
	);

	window_gesture_reset(&state);
	r=window_gesture_contact(seat,&touch,0,3,20,200);
	uint64_t pass=state.stream;
	window_gesture_check(!r&&pass,"a second candidate receives a stream ID");
	window_gesture_check(
		!window_seat_resolve_gesture(seat,pass,false,&owner_a)&&state.down==1,
		"pass replays exactly one DOWN"
	);
	r=window_gesture_contact(seat,&touch,0,-1,60,200);
	window_gesture_check(!r&&state.up==1,"passed stream delivers its final UP once");

	window_gesture_reset(&state);
	r=window_seat_set_gesture_regions(seat,&region,1,true,&owner_a);
	window_gesture_check(!r,"provisional candidate mode installs");
	r=window_gesture_contact(seat,&touch,0,4,20,200);
	uint64_t provisional=state.stream;
	window_gesture_check(!r&&state.down==1,"provisional mode delivers only DOWN");
	window_gesture_check(
		!window_seat_resolve_gesture(seat,provisional,true,&owner_a)&&state.cancel==1&&state.up==0,
		"claim cancels a provisional DOWN exactly once"
	);
	r=window_gesture_contact(seat,&touch,0,-1,20,200);
	window_gesture_check(!r&&state.up==0,"claimed contact cannot deliver a later UP");

	window_gesture_reset(&state);
	r=window_seat_set_gesture_regions(seat,&region,1,true,&owner_a);
	window_gesture_check(!r,"provisional pass mode installs");
	r=window_gesture_contact(seat,&touch,0,6,20,200);
	uint64_t provisional_pass=state.stream;
	window_gesture_check(!r&&state.down==1,"provisional pass delivers its DOWN");
	r=window_gesture_contact(seat,&touch,0,-1,20,200);
	window_seat_state seat_snapshot={0};
	(void)window_seat_get_state(seat,&seat_snapshot);
	window_gesture_check(!r&&state.up==0&&seat_snapshot.active_touches==1,
		"provisional UP remains pending until resolution");
	window_gesture_check(
		!window_seat_resolve_gesture(seat,provisional_pass,false,&owner_a)&&
			state.up==1&&seat_snapshot.active_touches==1,
		"pass releases a provisional UP exactly once"
	);
	(void)window_seat_get_state(seat,&seat_snapshot);
	window_gesture_check(seat_snapshot.active_touches==0,
		"provisional pass restores active touch count");

	window_gesture_reset(&state);
	(void)window_seat_set_gesture_regions(seat,&region,1,true,&owner_a);
	r=window_gesture_contact(seat,&touch,0,7,20,200);
	uint64_t provisional_claim=state.stream;
	(void)window_gesture_contact(seat,&touch,0,-1,20,200);
	window_gesture_check(
		!window_seat_resolve_gesture(seat,provisional_claim,true,&owner_a)&&
			state.cancel==1&&state.up==0,
		"claim after provisional UP cancels exactly once"
	);
	(void)window_seat_get_state(seat,&seat_snapshot);
	window_gesture_check(seat_snapshot.active_touches==0,
		"provisional claim restores active touch count");

	window_gesture_reset(&state);
	(void)window_seat_set_gesture_owner(seat,&owner_a);
	(void)window_seat_set_gesture_regions(seat,&region,1,false,&owner_a);
	(void)window_gesture_contact(seat,&touch,0,8,20,200);
	uint64_t stale=state.stream;
	window_gesture_check(!window_seat_set_gesture_owner(seat,&owner_b),
		"manager replacement revokes the old stream");
	window_gesture_check(
		window_seat_resolve_gesture(seat,stale,false,&owner_a)==EPERM,
		"old manager cannot resolve after replacement"
	);
	window_gesture_check(!window_seat_set_gesture_regions(seat,&region,1,false,&owner_b),
		"new manager can install after replacement");
	(void)window_seat_set_gesture_owner(seat,&owner_a);
	(void)window_seat_set_gesture_regions(seat,NULL,0,false,&owner_a);
	window_gesture_reset(&state);
	window_gesture_check(window_seat_remove_input(seat,&touch)==0,
		"direct pen source detaches cleanly");
	touch.kind=INPUT_DEVICE_TABLET;
	window_gesture_check(window_seat_add_input(seat,&touch)==0,
		"direct pen source can be registered");
	(void)window_seat_set_gesture_regions(seat,&region,1,false,&owner_a);
	window_gesture_reset(&state);
	(void)window_gesture_contact(seat,&touch,0,9,20,200);
	window_gesture_check(state.down==1&&state.begin==0,
		"pen contacts bypass the finger gesture gate");
	(void)window_gesture_contact(seat,&touch,0,-1,20,200);
	window_gesture_check(state.up==1,"pen contacts retain direct UP delivery");
	(void)window_seat_set_gesture_regions(seat,NULL,0,false,&owner_a);
	(void)window_seat_remove_input(seat,&touch);
	touch.kind=INPUT_DEVICE_TOUCHSCREEN;
	(void)window_seat_add_input(seat,&touch);

	window_gesture_reset(&state);
	(void)window_seat_set_gesture_owner(seat,&owner_a);
	(void)window_seat_set_gesture_regions(seat,&region,1,false,&owner_a);
	r=window_gesture_contact(seat,&touch,0,5,20,200);
	window_gesture_check(!r&&state.begin==1,"reset case starts a candidate");
	r=window_gesture_route(seat,&touch,EV_SYN,SYN_DROPPED,0);
	window_gesture_check(!r&&state.reset==1&&state.up==0,"SYN_DROPPED resets without replay");

	window_gesture_check(
		window_seat_set_gesture_regions(seat,NULL,WINDOW_SEAT_GESTURE_MAX_REGIONS+1U,false,&owner_a)==EINVAL,
		"more than 32 regions are rejected"
	);
	region.width=0;
	window_gesture_check(
		window_seat_set_gesture_regions(seat,&region,1,false,&owner_a)==EINVAL,
		"zero-area regions are rejected"
	);
	region.width=100;

	window_gesture_check(window_seat_remove_input(seat,&touch)==0,"touch source detaches cleanly");
	out:
	if(win)(void)window_destroy(win);
	if(seat)(void)window_seat_destroy(seat);
	if(compositor)(void)window_compositor_destroy(compositor);
	if(state.display.registered)(void)display_device_unregister(&state.display);
	free(buffer);
	return window_gesture_failures?EIO:r;
}

REGISTER_DRIVER_SELFTEST(
	window_gesture_seat,"gesture-seat-ownership",
	"window seat gesture ownership and retained-prefix routing",
	window_gesture_selftest,SELFTEST_DEFAULT
);
