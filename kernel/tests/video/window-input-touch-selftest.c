/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-input-touch-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/input/input.h>
#include<kernel/tests/selftest.h>
#include<kernel/video/window.h>
#include"../../video/window/seat-private.h"

#define WINDOW_INPUT_TOUCH_WIDTH 800U
#define WINDOW_INPUT_TOUCH_HEIGHT 600U
#define WINDOW_INPUT_TOUCH_PANEL_MAX 4095U
#define WINDOW_INPUT_TOUCH_EVENTS 32U
#define WINDOW_INPUT_TOUCH_SLOTS 20U

struct window_input_touch {
	bool active;
	int32_t tool;
	int32_t x;
	int32_t y;
	int32_t pressure;
	int32_t major;
	int32_t minor;
	int32_t orientation;
};

struct window_input_frame {
	int32_t num_touches;
	struct window_input_touch touches[WINDOW_INPUT_TOUCH_SLOTS];
};

typedef struct window_input_touch_state{
	display_device display;
	display_mode mode;
	window_seat_event*events;
	size_t capacity;
	size_t count;
	unsigned flush;
}window_input_touch_state;

static unsigned window_input_touch_failures;

static int window_input_touch_flush(device*dev,const area*dirty){
	window_input_touch_state*state=dev?dev->data:NULL;
	if(unlikely(!state||!dirty))RET(EINVAL);
	state->flush++;
	return 0;
}

static const display_ops window_input_touch_ops={
	.flush=window_input_touch_flush,
};

static display_driver window_input_touch_driver={
	.driver={
		.id="window-input-touch-selftest",
		.name="Window generic input touch self test",
		.type=DRIVER_DISPLAY,
	},
	.ops=&window_input_touch_ops,
};

static void window_input_touch_check(bool valid,const char*message){
	if(valid)return;
	window_input_touch_failures++;
	log_error("FAIL: %s",message);
}

static void window_input_touch_event(
	window_seat*seat,const window_seat_event*event,void*data
){
	window_input_touch_state*state=data;
	(void)seat;
	if(!state||!event)return;
	if(state->count<state->capacity)
		state->events[state->count]=*event;
	state->count++;
}

static void window_input_touch_reset(window_input_touch_state*state){
	memzero(state->events,sizeof(*state->events)*state->capacity);
	state->count=0;
}

static size_t window_input_touch_touches(const window_input_touch_state*state){
	size_t touches=0;
	for(size_t index=0;index<state->count&&index<state->capacity;index++)
		if(state->events[index].type>=WINDOW_SEAT_EVENT_TOUCH_DOWN&&
			state->events[index].type<=WINDOW_SEAT_EVENT_TOUCH_CANCEL)
			touches++;
	return touches;
}

static int window_input_touch_setup(input_dev*input){
	int r;
	if(!input)return EINVAL;
	memzero(input,sizeof(*input));
	input->name="window-input-touch";
	input->phys="input/window";
	input->kind=INPUT_DEVICE_TOUCHSCREEN;
	input->id.bustype=BUS_VIRTUAL;
	r=input_set_capability(input,EV_KEY,BTN_TOUCH);
	if(r)return r;
	r=input_mt_init_slots(input,WINDOW_INPUT_TOUCH_SLOTS,INPUT_MT_DIRECT);
	if(r)return r;
	for(unsigned code=ABS_MT_TOUCH_MAJOR;code<=ABS_MT_TOOL_Y;code++){
		if(code==ABS_MT_SLOT||code==ABS_MT_TOOL_TYPE||
			code==ABS_MT_TRACKING_ID)continue;
		r=input_set_abs_params(input,code,0,
			(int)WINDOW_INPUT_TOUCH_PANEL_MAX,0,0,0);
		if(r)return r;
	}
	return input_register_device(input);
}

static int window_input_touch_route(
	window_seat*seat,input_dev*device,input_event_data*events,size_t count
){
	for(size_t index=0;index<count;index++){
		int r=window_seat_route_input(seat,device,&events[index]);
		if(r)return r;
	}
	return 0;
}

static int window_input_touch_report(
	window_seat*seat,input_dev*input,const struct window_input_frame*frame,
	input_event_data*events
){
	size_t count;
	if(!seat||!input||!frame||!events||frame->num_touches<0||
		frame->num_touches>(int32_t)WINDOW_INPUT_TOUCH_SLOTS)return EINVAL;
	for(unsigned slot=0;slot<WINDOW_INPUT_TOUCH_SLOTS;slot++){
		const struct window_input_touch*touch=&frame->touches[slot];
		unsigned tool=MT_TOOL_FINGER;
		input_mt_slot(input,slot);
		if(touch->active&&touch->tool>=MT_TOOL_FINGER&&
			touch->tool<=MT_TOOL_MAX)
			tool=(unsigned)touch->tool;
		input_mt_report_slot_state(input,tool,touch->active);
		if(!touch->active)continue;
		input_report_abs(input,ABS_MT_TOOL_TYPE,(int)tool);
		input_report_abs(input,ABS_MT_TOUCH_MAJOR,touch->major);
		input_report_abs(input,ABS_MT_TOUCH_MINOR,touch->minor);
		input_report_abs(input,ABS_MT_ORIENTATION,touch->orientation);
		input_report_abs(input,ABS_MT_PRESSURE,touch->pressure);
		input_report_abs(input,ABS_MT_POSITION_X,touch->x);
		input_report_abs(input,ABS_MT_POSITION_Y,touch->y);
	}
	input_report_key(input,BTN_TOUCH,frame->num_touches>0);
	input_sync(input);
	count=input_fetch_events(input,events,INPUT_EVENT_QUEUE_LEN);
	return window_input_touch_route(seat,input,events,count);
}

static bool window_input_touch_has(
	const window_input_touch_state*state,window_seat_event_type type,
	uint32_t slot,int64_t x,int64_t y
){
	for(size_t index=0;index<state->count&&index<state->capacity;index++){
		const window_seat_event*event=&state->events[index];
		if(event->type==type&&event->slot==slot&&
			event->global_x==x&&event->global_y==y)return true;
	}
	return false;
}

static int window_input_touch_selftest(void){
	input_event_data*events=NULL;
	window_seat_event*seat_events=NULL;
	struct window_input_frame frame={0};
	window_input_touch_state state={
		.mode={
			.id=0,
			.width=WINDOW_INPUT_TOUCH_WIDTH,
			.height=WINDOW_INPUT_TOUCH_HEIGHT,
			.stride=WINDOW_INPUT_TOUCH_WIDTH*4U,
			.buffer_length=WINDOW_INPUT_TOUCH_WIDTH*WINDOW_INPUT_TOUCH_HEIGHT*4U,
			.format=FORMAT_RGBA8888,
		},
	};
	device dev={
		.driver=&window_input_touch_driver.driver,
		.data=&state,
	};
	window_config config={
		.id=1,
		.width=WINDOW_INPUT_TOUCH_WIDTH,
		.height=WINDOW_INPUT_TOUCH_HEIGHT,
		.format=FORMAT_RGBA8888,
		.opacity=255,
		.visible=true,
	};
	window_seat_state seat_state={0};
	input_dev*input=NULL;
	window_compositor*compositor=NULL;
	window_desktop*desktop=NULL;
	window_seat*seat=NULL;
	window*win=NULL;
	void*buffer=NULL;
	bool seated=false;
	bool input_registered=false;
	int r;

	window_input_touch_failures=0;
	if(!(buffer=zalloc(state.mode.buffer_length)))return ENOMEM;
	if(!(input=zalloc(sizeof(*input)))){free(buffer);return ENOMEM;}
	if(!(events=zalloc(sizeof(*events)*INPUT_EVENT_QUEUE_LEN))){
		free(input);free(buffer);return ENOMEM;
	}
	if(!(seat_events=zalloc(sizeof(*seat_events)*WINDOW_INPUT_TOUCH_EVENTS))){
		free(events);free(input);free(buffer);return ENOMEM;
	}
	state.events=seat_events;
	state.capacity=WINDOW_INPUT_TOUCH_EVENTS;
	r=display_device_init(
		&state.display,&dev,buffer,state.mode.buffer_length,&state.mode,1,0
	);
	if(!r)r=window_compositor_create(&dev,&compositor);
	if(!r)r=window_compositor_active_desktop(compositor,&desktop);
	if(!r)r=window_create_on_desktop(desktop,&config,&win);
	if(!r)r=window_compositor_commit(compositor);
	if(!r)r=window_seat_create(
		compositor,window_input_touch_event,&state,&seat
	);
	window_input_touch_check(
		!r&&seat,"a composited output accepts an input seat for touch"
	);
	if(!r){
		r=window_input_touch_setup(input);
		input_registered=!r;
	}
	window_input_touch_check(
		!r&&input_registered&&input->mt_slot_count==WINDOW_INPUT_TOUCH_SLOTS&&
			input_test_capability(input,EV_KEY,BTN_TOUCH)&&
			input_test_capability(input,EV_ABS,ABS_MT_POSITION_X),
		"the generic input core registers the multitouch device"
	);
	if(!r){
		r=window_seat_add_input(seat,input);
		seated=!r;
	}
	window_input_touch_check(
		!r&&seated&&window_seat_get_state(seat,&seat_state)==0&&
			seat_state.input_count==1,
		"the seat accepts the generic touchscreen as a direct input source"
	);
	if(!r&&seated){
		window_input_touch_reset(&state);
		frame.num_touches=1;
		frame.touches[0]=(struct window_input_touch){
			.active=true,
			.tool=MT_TOOL_FINGER,
			.x=2048,
			.y=1024,
			.pressure=50,
		};
		r=window_input_touch_report(seat,input,&frame,events);
		window_input_touch_check(
			r==0&&window_input_touch_touches(&state)==1&&
				window_input_touch_has(
					&state,WINDOW_SEAT_EVENT_TOUCH_DOWN,0,399,149
				)&&window_seat_get_state(seat,&seat_state)==0&&
				seat_state.active_touches==1&&
				seat_state.pointer_x==399&&seat_state.pointer_y==149,
			"the seat scales a press from the panel range to the output"
		);
		window_input_touch_reset(&state);
		frame.touches[0].x=WINDOW_INPUT_TOUCH_PANEL_MAX;
		frame.touches[0].y=WINDOW_INPUT_TOUCH_PANEL_MAX;
		r=window_input_touch_report(seat,input,&frame,events);
		window_input_touch_check(
			r==0&&window_input_touch_touches(&state)==1&&
				window_input_touch_has(
					&state,WINDOW_SEAT_EVENT_TOUCH_MOTION,0,
					WINDOW_INPUT_TOUCH_WIDTH-1,
					WINDOW_INPUT_TOUCH_HEIGHT-1
				),
			"a one-finger move reaches the compositor at the far corner"
		);
		window_input_touch_reset(&state);
		frame.num_touches=2;
		frame.touches[1]=(struct window_input_touch){
			.active=true,
			.tool=MT_TOOL_FINGER,
			.x=0,
			.y=0,
			.pressure=60,
		};
		r=window_input_touch_report(seat,input,&frame,events);
		window_input_touch_check(
			r==0&&window_input_touch_touches(&state)==2&&
				window_input_touch_has(
					&state,WINDOW_SEAT_EVENT_TOUCH_DOWN,1,0,0
				)&&window_seat_get_state(seat,&seat_state)==0&&
				seat_state.active_touches==2,
			"a second contact down reports its own slot and position"
		);
		window_input_touch_reset(&state);
		frame.touches[0].x=1024;
		frame.touches[0].y=2048;
		frame.touches[1].x=WINDOW_INPUT_TOUCH_PANEL_MAX;
		frame.touches[1].y=0;
		r=window_input_touch_report(seat,input,&frame,events);
		window_input_touch_check(
			r==0&&window_input_touch_touches(&state)==2&&
				window_input_touch_has(
					&state,WINDOW_SEAT_EVENT_TOUCH_MOTION,0,199,299
				)&&window_input_touch_has(
					&state,WINDOW_SEAT_EVENT_TOUCH_MOTION,1,
					WINDOW_INPUT_TOUCH_WIDTH-1,0
				),
			"both active contacts move independently in one frame"
		);
		window_input_touch_reset(&state);
		frame.num_touches=1;
		frame.touches[0].active=false;
		r=window_input_touch_report(seat,input,&frame,events);
		window_input_touch_check(
			r==0&&window_input_touch_touches(&state)==2&&
				window_input_touch_has(
					&state,WINDOW_SEAT_EVENT_TOUCH_UP,0,199,299
				)&&window_seat_get_state(seat,&seat_state)==0&&
				seat_state.active_touches==1,
			"releasing one contact leaves the other contact active"
		);
		window_input_touch_reset(&state);
		frame.num_touches=0;
		frame.touches[1].active=false;
		r=window_input_touch_report(seat,input,&frame,events);
		window_input_touch_check(
			r==0&&window_input_touch_touches(&state)==1&&
				window_input_touch_has(
					&state,WINDOW_SEAT_EVENT_TOUCH_UP,1,799,0
				)&&window_seat_get_state(seat,&seat_state)==0&&
				!seat_state.active_touches,
			"releasing the last contact leaves the seat idle"
		);
		window_input_touch_reset(&state);
		frame.num_touches=1;
		frame.touches[0]=(struct window_input_touch){
			.active=true,
			.tool=MT_TOOL_FINGER,
			.x=100,
			.y=200,
			.pressure=20,
		};
		r=window_input_touch_report(seat,input,&frame,events);
		window_input_touch_check(
			r==0&&window_input_touch_touches(&state)==1&&
				window_input_touch_has(
					&state,WINDOW_SEAT_EVENT_TOUCH_DOWN,0,19,29
				)&&window_seat_get_state(seat,&seat_state)==0&&
				seat_state.active_touches==1,
			"a released slot is reusable for a new contact"
		);
		window_input_touch_reset(&state);
		frame.num_touches=0;
		frame.touches[0].active=false;
		r=window_input_touch_report(seat,input,&frame,events);
		window_input_touch_check(
			r==0&&window_input_touch_touches(&state)==1&&
				window_input_touch_has(
					&state,WINDOW_SEAT_EVENT_TOUCH_UP,0,19,29
				)&&window_seat_get_state(seat,&seat_state)==0&&
				!seat_state.active_touches,
			"the reused contact releases cleanly"
		);
		/* A device that goes away with a finger down, as an injector's does. */
		window_input_touch_reset(&state);
		frame.num_touches=1;
		frame.touches[0]=(struct window_input_touch){
			.active=true,
			.tool=MT_TOOL_FINGER,
			.x=100,
			.y=200,
			.pressure=20,
		};
		r=window_input_touch_report(seat,input,&frame,events);
		window_input_touch_check(
			r==0&&window_seat_get_state(seat,&seat_state)==0&&
				seat_state.active_touches==1,
			"a contact is held while its device is removed"
		);
		window_input_touch_reset(&state);
		window_input_touch_check(
			window_seat_remove_input(seat,input)==0&&
				window_input_touch_touches(&state)==1&&
				state.events[0].type==WINDOW_SEAT_EVENT_TOUCH_CANCEL&&
				window_seat_get_state(seat,&seat_state)==0&&
				!seat_state.active_touches,
			"removing a device cancels its held contacts without any lift event"
		);
		seated=false;
	}
	if(win)(void)window_destroy(win);
	if(seat)(void)window_seat_destroy(seat);
	if(compositor)(void)window_compositor_destroy(compositor);
	if(state.display.registered)(void)display_device_unregister(&state.display);
	if(input_registered)(void)input_unregister_device(input);
	free(input);
	free(seat_events);
	free(events);
	free(buffer);
	return window_input_touch_failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	window_input_touch,"window-input-touch",
	"window seat delivery of generic input touch frames",
	window_input_touch_selftest,SELFTEST_DEFAULT
);
