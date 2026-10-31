/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-hbtp-touch-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/input/hbtp.h>
#include<kernel/interaction/input/input.h>
#include<kernel/tests/selftest.h>
#include<kernel/video/window.h>
#include"../../video/window/seat-private.h"

#define WINDOW_HBTP_TOUCH_WIDTH 800U
#define WINDOW_HBTP_TOUCH_HEIGHT 600U
#define WINDOW_HBTP_TOUCH_PANEL_MAX 4095U
#define WINDOW_HBTP_TOUCH_EVENTS 32U

typedef struct window_hbtp_touch_state{
	display_device display;
	display_mode mode;
	window_seat_event*events;
	size_t capacity;
	size_t count;
	unsigned flush;
}window_hbtp_touch_state;

static unsigned window_hbtp_touch_failures;

static int window_hbtp_touch_flush(device*dev,const area*dirty){
	window_hbtp_touch_state*state=dev?dev->data:NULL;
	if(unlikely(!state||!dirty))RET(EINVAL);
	state->flush++;
	return 0;
}

static const display_ops window_hbtp_touch_ops={
	.flush=window_hbtp_touch_flush,
};

static display_driver window_hbtp_touch_driver={
	.driver={
		.id="window-hbtp-touch-selftest",
		.name="Window HBTP touch self test",
		.type=DRIVER_DISPLAY,
	},
	.ops=&window_hbtp_touch_ops,
};

static void window_hbtp_touch_check(bool valid,const char*message){
	if(valid)return;
	window_hbtp_touch_failures++;
	log_error("FAIL: %s",message);
}

static void window_hbtp_touch_event(
	window_seat*seat,const window_seat_event*event,void*data
){
	window_hbtp_touch_state*state=data;
	(void)seat;
	if(!state||!event)return;
	if(state->count<state->capacity)
		state->events[state->count]=*event;
	state->count++;
}

static void window_hbtp_touch_reset(window_hbtp_touch_state*state){
	memzero(state->events,sizeof(*state->events)*state->capacity);
	state->count=0;
}

static size_t window_hbtp_touch_touches(const window_hbtp_touch_state*state){
	size_t touches=0;
	for(size_t index=0;index<state->count&&index<state->capacity;index++)
		if(state->events[index].type>=WINDOW_SEAT_EVENT_TOUCH_DOWN&&
			state->events[index].type<=WINDOW_SEAT_EVENT_TOUCH_CANCEL)
			touches++;
	return touches;
}

static int window_hbtp_touch_route(
	window_seat*seat,input_dev*device,input_event_data*events,size_t count
){
	for(size_t index=0;index<count;index++){
		int r=window_seat_route_input(seat,device,&events[index]);
		if(r)return r;
	}
	return 0;
}

static bool window_hbtp_touch_has(
	const window_hbtp_touch_state*state,window_seat_event_type type,
	uint32_t slot,int64_t x,int64_t y
){
	for(size_t index=0;index<state->count&&index<state->capacity;index++){
		const window_seat_event*event=&state->events[index];
		if(event->type==type&&event->slot==slot&&
			event->global_x==x&&event->global_y==y)return true;
	}
	return false;
}

static int window_hbtp_touch_report(
	window_seat*seat,hbtp_device*hbtp,const struct hbtp_input_mt*frame,
	input_event_data*events
){
	size_t count;
	int r=hbtp_report_touch(hbtp,frame,0);
	if(r)return r;
	count=input_fetch_events(&hbtp->input,events,INPUT_EVENT_QUEUE_LEN);
	return window_hbtp_touch_route(seat,&hbtp->input,events,count);
}

static int window_hbtp_touch_selftest(void){
	struct hbtp_input_absinfo params[HBTP_ABS_MT_COUNT];
	input_event_data*events=NULL;
	window_seat_event*seat_events=NULL;
	struct hbtp_input_mt frame={0};
	window_hbtp_touch_state state={
		.mode={
			.id=0,
			.width=WINDOW_HBTP_TOUCH_WIDTH,
			.height=WINDOW_HBTP_TOUCH_HEIGHT,
			.stride=WINDOW_HBTP_TOUCH_WIDTH*4U,
			.buffer_length=WINDOW_HBTP_TOUCH_WIDTH*WINDOW_HBTP_TOUCH_HEIGHT*4U,
			.format=FORMAT_RGBA8888,
		},
	};
	device dev={
		.driver=&window_hbtp_touch_driver.driver,
		.data=&state,
	};
	window_config config={
		.id=1,
		.width=WINDOW_HBTP_TOUCH_WIDTH,
		.height=WINDOW_HBTP_TOUCH_HEIGHT,
		.format=FORMAT_RGBA8888,
		.opacity=255,
		.visible=true,
	};
	window_seat_state seat_state={0};
	hbtp_device*hbtp=NULL;
	window_compositor*compositor=NULL;
	window_desktop*desktop=NULL;
	window_seat*seat=NULL;
	window*win=NULL;
	void*buffer=NULL;
	bool seated=false;
	int r;

	window_hbtp_touch_failures=0;
	if(!(buffer=zalloc(state.mode.buffer_length)))return ENOMEM;
	if(!(hbtp=zalloc(sizeof(*hbtp)))){free(buffer);return ENOMEM;}
	if(!(events=zalloc(sizeof(*events)*INPUT_EVENT_QUEUE_LEN))){
		free(hbtp);free(buffer);return ENOMEM;
	}
	if(!(seat_events=zalloc(sizeof(*seat_events)*WINDOW_HBTP_TOUCH_EVENTS))){
		free(events);free(hbtp);free(buffer);return ENOMEM;
	}
	state.events=seat_events;
	state.capacity=WINDOW_HBTP_TOUCH_EVENTS;
	hbtp_device_init(hbtp);
	for(unsigned int index=0;index<ARRAY_SIZE(params);index++)
		params[index]=(struct hbtp_input_absinfo){
			.active=true,
			.code=HBTP_ABS_MT_FIRST+index,
			.minimum=0,
			.maximum=WINDOW_HBTP_TOUCH_PANEL_MAX,
		};
	r=display_device_init(
		&state.display,&dev,buffer,state.mode.buffer_length,&state.mode,1,0
	);
	if(!r)r=window_compositor_create(&dev,&compositor);
	if(!r)r=window_compositor_active_desktop(compositor,&desktop);
	if(!r)r=window_create_on_desktop(desktop,&config,&win);
	if(!r)r=window_compositor_commit(compositor);
	if(!r)r=window_seat_create(
		compositor,window_hbtp_touch_event,&state,&seat
	);
	window_hbtp_touch_check(
		!r&&seat,"a composited output accepts an input seat for touch"
	);
	if(!r)r=hbtp_create_input(hbtp,params,ARRAY_SIZE(params));
	window_hbtp_touch_check(
		!r&&hbtp->input_registered,
		"HBTP registers its multitouch device with the input core"
	);
	if(!r){
		r=window_seat_add_input(seat,&hbtp->input);
		seated=!r;
	}
	window_hbtp_touch_check(
		!r&&seated&&window_seat_get_state(seat,&seat_state)==0&&
			seat_state.input_count==1,
		"the seat accepts the HBTP touchscreen as a direct input source"
	);
	if(!r&&seated){
		window_hbtp_touch_reset(&state);
		frame.num_touches=1;
		frame.touches[0]=(struct hbtp_input_touch){
			.active=true,
			.tool=MT_TOOL_FINGER,
			.x=2048,
			.y=1024,
			.pressure=50,
		};
		r=window_hbtp_touch_report(seat,hbtp,&frame,events);
		window_hbtp_touch_check(
			r==0&&window_hbtp_touch_touches(&state)==1&&
				window_hbtp_touch_has(
					&state,WINDOW_SEAT_EVENT_TOUCH_DOWN,0,399,149
				)&&
				window_seat_get_state(seat,&seat_state)==0&&
				seat_state.active_touches==1&&
				seat_state.pointer_x==399&&seat_state.pointer_y==149,
			"the seat scales a press from the panel range to the output"
		);
		window_hbtp_touch_reset(&state);
		frame.touches[0].x=WINDOW_HBTP_TOUCH_PANEL_MAX;
		frame.touches[0].y=WINDOW_HBTP_TOUCH_PANEL_MAX;
		r=window_hbtp_touch_report(seat,hbtp,&frame,events);
		window_hbtp_touch_check(
			r==0&&window_hbtp_touch_touches(&state)==1&&
				window_hbtp_touch_has(
					&state,WINDOW_SEAT_EVENT_TOUCH_MOTION,0,
					WINDOW_HBTP_TOUCH_WIDTH-1,
					WINDOW_HBTP_TOUCH_HEIGHT-1
				),
			"a one-finger move reaches the compositor at the far corner"
		);
		window_hbtp_touch_reset(&state);
		frame.num_touches=2;
		frame.touches[1]=(struct hbtp_input_touch){
			.active=true,
			.tool=MT_TOOL_FINGER,
			.x=0,
			.y=0,
			.pressure=60,
		};
		r=window_hbtp_touch_report(seat,hbtp,&frame,events);
		window_hbtp_touch_check(
			r==0&&window_hbtp_touch_touches(&state)==2&&
				window_hbtp_touch_has(
					&state,WINDOW_SEAT_EVENT_TOUCH_DOWN,1,0,0
			)&&window_seat_get_state(seat,&seat_state)==0&&
				seat_state.active_touches==2,
			"a second contact down reports its own slot and position"
		);
		window_hbtp_touch_reset(&state);
		frame.touches[0].x=1024;
		frame.touches[0].y=2048;
		frame.touches[1].x=WINDOW_HBTP_TOUCH_PANEL_MAX;
		frame.touches[1].y=0;
		r=window_hbtp_touch_report(seat,hbtp,&frame,events);
		window_hbtp_touch_check(
			r==0&&window_hbtp_touch_touches(&state)==2&&
				window_hbtp_touch_has(
					&state,WINDOW_SEAT_EVENT_TOUCH_MOTION,0,199,299
				)&&window_hbtp_touch_has(
					&state,WINDOW_SEAT_EVENT_TOUCH_MOTION,1,
					WINDOW_HBTP_TOUCH_WIDTH-1,0
				),
			"both active contacts move independently in one frame"
		);
		window_hbtp_touch_reset(&state);
		frame.num_touches=1;
		frame.touches[0].active=false;
		r=window_hbtp_touch_report(seat,hbtp,&frame,events);
		window_hbtp_touch_check(
			r==0&&window_hbtp_touch_touches(&state)==2&&
				window_hbtp_touch_has(
					&state,WINDOW_SEAT_EVENT_TOUCH_UP,0,199,299
			)&&window_seat_get_state(seat,&seat_state)==0&&
				seat_state.active_touches==1,
			"releasing one contact leaves the other contact active"
		);
		window_hbtp_touch_reset(&state);
		frame.num_touches=0;
		frame.touches[1].active=false;
		r=window_hbtp_touch_report(seat,hbtp,&frame,events);
		window_hbtp_touch_check(
			r==0&&window_hbtp_touch_touches(&state)==1&&
				window_hbtp_touch_has(
					&state,WINDOW_SEAT_EVENT_TOUCH_UP,1,799,0
			)&&window_seat_get_state(seat,&seat_state)==0&&
				!seat_state.active_touches,
			"releasing the last contact leaves the seat idle"
		);
		window_hbtp_touch_reset(&state);
		frame.num_touches=1;
		frame.touches[0]=(struct hbtp_input_touch){
			.active=true,
			.tool=MT_TOOL_FINGER,
			.x=100,
			.y=200,
			.pressure=20,
		};
		r=window_hbtp_touch_report(seat,hbtp,&frame,events);
		window_hbtp_touch_check(
			r==0&&window_hbtp_touch_touches(&state)==1&&
				window_hbtp_touch_has(
					&state,WINDOW_SEAT_EVENT_TOUCH_DOWN,0,19,29
				)&&window_seat_get_state(seat,&seat_state)==0&&
				seat_state.active_touches==1,
			"a released slot is reusable for a new contact"
		);
		window_hbtp_touch_reset(&state);
		frame.num_touches=0;
		frame.touches[0].active=false;
		r=window_hbtp_touch_report(seat,hbtp,&frame,events);
		window_hbtp_touch_check(
			r==0&&window_hbtp_touch_touches(&state)==1&&
				window_hbtp_touch_has(
					&state,WINDOW_SEAT_EVENT_TOUCH_UP,0,19,29
			)&&window_seat_get_state(seat,&seat_state)==0&&
				!seat_state.active_touches,
			"the reused contact releases cleanly"
		);
		window_hbtp_touch_check(
			window_seat_remove_input(seat,&hbtp->input)==0,
			"the HBTP source detaches from the seat cleanly"
		);
	}
	if(win)(void)window_destroy(win);
	if(seat)(void)window_seat_destroy(seat);
	if(compositor)(void)window_compositor_destroy(compositor);
	if(state.display.registered)(void)display_device_unregister(&state.display);
	hbtp_destroy_input(hbtp);
	free(hbtp);
	free(seat_events);
	free(events);
	free(buffer);
	return window_hbtp_touch_failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	window_hbtp_touch,"window-hbtp-touch",
	"window seat delivery of HBTP touch frames",
	window_hbtp_touch_selftest,SELFTEST_DEFAULT
);
