/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-safe-area-selftest"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/input/input.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task-api.h>
#include<kernel/video/seat.h>
#include<kernel/video/window.h>
#include"../../video/window/device-private.h"
#include"../../video/window/seat-private.h"

extern void video_check(bool ok,const char*what);

#define WINDOW_SAFE_AREA_SIZE 240U
#define WINDOW_SAFE_AREA_EVENT_MAX 32U

typedef struct window_safe_area_fixture{
	display_device display;
	display_mode modes[2];
	device dev;
	uint8_t*output;
	window_seat_event events[WINDOW_SAFE_AREA_EVENT_MAX];
	size_t event_count;
	uint64_t input_sequence;
}window_safe_area_fixture;

static unsigned window_safe_area_passed;
static unsigned window_safe_area_failed;

static int window_safe_area_flush(device*dev,const area*dirty){
	(void)dev;
	return dirty?0:EINVAL;
}

static int window_safe_area_set_mode(device*dev,const display_mode*mode){
	(void)dev;
	(void)mode;
	task_yield();
	return 0;
}

static const display_ops window_safe_area_ops={
	.set_mode=window_safe_area_set_mode,
	.flush=window_safe_area_flush,
};

static display_driver window_safe_area_driver={
	.driver={
		.id="window-safe-area-selftest",
		.name="Window safe-area self test",
		.type=DRIVER_DISPLAY,
	},
	.ops=&window_safe_area_ops,
};

static void window_safe_area_check(bool good,const char*message){
	video_check(good,message);
	if(good)window_safe_area_passed++,log_debug("PASS: %s",message);
	else window_safe_area_failed++,log_error("FAIL: %s",message);
}

static void window_safe_area_event(
	window_seat*seat,const window_seat_event*event,void*data
){
	window_safe_area_fixture*fixture=data;
	(void)seat;
	if(fixture&&event&&fixture->event_count<ARRAY_SIZE(fixture->events))
		fixture->events[fixture->event_count++]=*event;
}

static void window_safe_area_reset_events(window_safe_area_fixture*fixture){
	fixture->event_count=0;
	memzero(fixture->events,sizeof(fixture->events));
}

static bool window_safe_area_has_target(
	const window_safe_area_fixture*fixture,uint32_t id
){
	for(size_t index=0;index<fixture->event_count;index++)
		if(fixture->events[index].has_target&&
			fixture->events[index].target.config.id==id)return true;
	return false;
}

static bool window_safe_area_has_touch_down(
	const window_safe_area_fixture*fixture,uint32_t id
){
	for(size_t index=0;index<fixture->event_count;index++)
		if(fixture->events[index].type==WINDOW_SEAT_EVENT_TOUCH_DOWN&&
			fixture->events[index].has_target&&
			fixture->events[index].target.config.id==id)return true;
	return false;
}

static int window_safe_area_caps_read(
	window_safe_area_fixture*fixture,uint32_t*width,uint32_t*radius,bool*safe
){
	window_device windowdev={.display=&fixture->dev,.index=7};
	window_request request={.device=&windowdev};
	const void*data;
	size_t length;
	ipcbus_view value,radii;
	int64_t caps_width,caps_height,features,caps_radius;
	bool has_safe;
	if(window_method_caps(&request)!=0||!request.replying)return ENODEV;
	ipcbus_write_map_end(&request.reply);
	if(ipcbus_writer_finish(&request.reply,&data,&length)!=0){
		ipcbus_writer_fini(&request.reply);
		return EPROTO;
	}
	value=ipcbus_view_root(data,length,NULL);
	if(!ipcbus_view_int(ipcbus_view_get(value,"width"),&caps_width)||
		!ipcbus_view_int(ipcbus_view_get(value,"height"),&caps_height)||
		!ipcbus_view_int(ipcbus_view_get(value,"features"),&features)){
		ipcbus_writer_fini(&request.reply);
		return EPROTO;
	}
	has_safe=(features&WINDOW_FEATURE_SAFE_AREA)!=0;
	caps_radius=0;
	radii=ipcbus_view_get(value,"cornerRadii");
	if(has_safe&&!radii.at){
		ipcbus_writer_fini(&request.reply);
		return EPROTO;
	}
	for(size_t index=0;has_safe&&index<DISPLAY_SAFE_AREA_CORNER_COUNT;index++)
		if(!ipcbus_view_int(ipcbus_view_at(radii,index),&caps_radius)){
			ipcbus_writer_fini(&request.reply);
			return EPROTO;
		}
	ipcbus_writer_fini(&request.reply);
	if(width)*width=(uint32_t)caps_width;
	if(radius)*radius=(uint32_t)caps_radius;
	if(safe)*safe=has_safe;
	(void)caps_height;
	return 0;
}

static bool window_safe_area_caps_match(window_safe_area_fixture*fixture){
	uint32_t width,radius;
	bool safe;
	return window_safe_area_caps_read(fixture,&width,&radius,&safe)==0&&
		width==WINDOW_SAFE_AREA_SIZE&&safe&&radius==20;
}

typedef struct window_safe_area_caps_race{
	window_safe_area_fixture*fixture;
	completion start;
}window_safe_area_caps_race;

static int window_safe_area_caps_writer(void*arg){
	window_safe_area_caps_race*race=arg;
	display_safe_area safe={0};
	(void)wait_for_completion_uninterruptible(&race->start);
	for(unsigned index=0;index<512;index++){
		unsigned mode_index=index&1U;
		display_mode_set(&race->fixture->dev,mode_index);
		safe=(display_safe_area){0};
		safe.corner_radius[0]=safe.corner_radius[1]=
			safe.corner_radius[2]=safe.corner_radius[3]=mode_index?30:20;
		display_device_set_safe_area(&race->fixture->display,&safe);
		task_yield();
	}
	return 0;
}

static int window_safe_area_touch_event(
	window_seat*seat,input_dev*device,window_safe_area_fixture*fixture,
	unsigned type,unsigned code,int value
){
	input_event_data event={
		.timestamp_ms=++fixture->input_sequence,
		.sequence=fixture->input_sequence,
		.type=(uint16_t)type,
		.code=(uint16_t)code,
		.value=value,
	};
	return window_seat_route_input(seat,device,&event);
}

void test_window_safe_area(void){
	static window_safe_area_fixture fixture;
	static input_dev touch;
	static window_safe_area_caps_race race;
	display_safe_area safe={0};
	window_compositor*compositor=NULL;
	window_desktop*desktop=NULL;
	window_seat*seat=NULL;
	window*full=NULL,*largest=NULL;
	window_config full_config={
		.id=901,.width=WINDOW_SAFE_AREA_SIZE,.height=WINDOW_SAFE_AREA_SIZE,
		.format=FORMAT_RGBA8888,.opacity=255,.visible=true,
	};
	window_config largest_config={
		.id=902,.x=6,.y=6,.width=228,.height=228,
		.format=FORMAT_RGBA8888,.opacity=255,.visible=true,
	};
	int r;

	memzero(&fixture,sizeof(fixture));
	memzero(&touch,sizeof(touch));
	race.fixture=&fixture;
	window_safe_area_passed=window_safe_area_failed=0;
	fixture.output=zalloc(320U*WINDOW_SAFE_AREA_SIZE*4U);
	window_safe_area_check(fixture.output!=NULL,
		"allocate a production output for safe-area window routing");
	if(!fixture.output)goto out;
	fixture.modes[0]=(display_mode){
		.id=0,.width=WINDOW_SAFE_AREA_SIZE,.height=WINDOW_SAFE_AREA_SIZE,
		.stride=WINDOW_SAFE_AREA_SIZE*4U,
		.buffer_length=WINDOW_SAFE_AREA_SIZE*WINDOW_SAFE_AREA_SIZE*4U,
		.format=FORMAT_RGBA8888,
	};
	fixture.modes[1]=(display_mode){
		.id=1,.width=320,.height=WINDOW_SAFE_AREA_SIZE,
		.stride=320U*4U,
		.buffer_length=320U*WINDOW_SAFE_AREA_SIZE*4U,
		.format=FORMAT_RGBA8888,
	};
	fixture.dev=(device){
		.driver=&window_safe_area_driver.driver,
		.data=&fixture,
	};
	r=display_device_init_private(
		&fixture.display,&fixture.dev,fixture.output,
		fixture.modes[1].buffer_length,fixture.modes,ARRAY_SIZE(fixture.modes),0
	);
	window_safe_area_check(!r,"initialize a production window output");
	if(r)goto out;
	if(!r)r=window_compositor_create(&fixture.dev,&compositor);
	if(!r)r=window_compositor_active_desktop(compositor,&desktop);
	window_safe_area_check(!r,"create the production window compositor");
	if(r)goto out;
	r=window_create_on_desktop(desktop,&full_config,&full);
	window_safe_area_check(!r&&full,
		"window_create accepts a full output before safe geometry is published");
	if(r)goto out;
	r=window_seat_create(compositor,window_safe_area_event,&fixture,&seat);
	window_safe_area_check(!r&&seat,"a production seat binds to the output compositor");
	if(r)goto out;
	touch.name="window-safe-area-touch";
	touch.kind=INPUT_DEVICE_TOUCHSCREEN;
	touch.properties=INPUT_PROP_DIRECT;
	window_safe_area_check(
		input_set_capability(&touch,EV_KEY,BTN_TOUCH)==0&&
		input_set_abs_params(&touch,ABS_MT_SLOT,0,0,0,0,0)==0&&
		input_set_abs_params(&touch,ABS_MT_TRACKING_ID,-1,65535,0,0,0)==0&&
		input_set_abs_params(&touch,ABS_MT_POSITION_X,0,239,0,0,0)==0&&
		input_set_abs_params(&touch,ABS_MT_POSITION_Y,0,239,0,0,0)==0&&
		window_seat_add_input(seat,&touch)==0,
		"a production seat accepts a direct touchscreen source");

	safe.corner_radius[0]=200;
	safe.corner_radius[2]=200;
	display_device_set_safe_area(&fixture.display,&safe);
	window_safe_area_reset_events(&fixture);
	r=window_seat_set_pointer_position(seat,199,199);
	window_safe_area_check(!r&&!window_safe_area_has_target(&fixture,full->id),
		"hit-test and the seat reject a diagonally overlapping safe corner");

	if(full){
		r=window_destroy(full);
		window_safe_area_check(!r,"destroy the unrestricted production window");
		full=NULL;
	}
	safe=(display_safe_area){0};
	safe.corner_radius[0]=20,safe.corner_radius[1]=20;
	safe.corner_radius[2]=20,safe.corner_radius[3]=20;
	display_device_set_safe_area(&fixture.display,&safe);
	window_safe_area_check(window_safe_area_caps_match(&fixture),
		"production Caps publishes dimensions and safe geometry from one snapshot");
	{
		task*writer;
		unsigned mismatches=0;
		completion_init(&race.start,"window-safe-area-caps-start");
		writer=task_create_kernel_ex(
			"window-safe-area-caps",window_safe_area_caps_writer,&race,
			TASK_PRIORITY_DEFAULT,false
		);
		window_safe_area_check(writer!=NULL,
			"start a mode and safe-area publisher for the Caps race");
		if(writer){
			if(task_start(writer)==0){
				complete(&race.start);
				for(unsigned index=0;index<2048;index++){
					uint32_t width,radius;
					bool has_safe;
					int caps_result=window_safe_area_caps_read(
						&fixture,&width,&radius,&has_safe
					);
					if(!caps_result&&has_safe&&
						((width==240&&radius!=20)||(width==320&&radius!=30)))
						mismatches++;
					task_yield();
				}
				(void)task_join(writer,NULL);
			}else task_free(writer),writer=NULL;
		}
		window_safe_area_check(mismatches==0,
			"Caps never combines a mode dimension with another safe-area snapshot");
	}
	(void)display_mode_set(&fixture.dev,0);
	display_device_set_safe_area(&fixture.display,&safe);
	r=window_create_on_desktop(desktop,&largest_config,&largest);
	window_safe_area_check(!r&&largest,
		"window_create accepts the largest rectangle for four rounded corners");
	if(!r){
		window_safe_area_reset_events(&fixture);
		r=window_seat_set_pointer_position(seat,0,0);
		window_safe_area_check(!r&&!window_safe_area_has_target(&fixture,largest->id),
			"the production seat blocks pointer hit-test in a rounded corner");
		window_safe_area_reset_events(&fixture);
		r=window_seat_set_pointer_position(seat,6,6);
		window_safe_area_check(!r&&window_safe_area_has_target(&fixture,largest->id),
			"the production seat routes pointer hit-test inside the safe rectangle");
		window_safe_area_reset_events(&fixture);
		r=window_safe_area_touch_event(seat,&touch,&fixture,
			EV_ABS,ABS_MT_SLOT,0);
		if(!r)r=window_safe_area_touch_event(seat,&touch,&fixture,
			EV_ABS,ABS_MT_TRACKING_ID,1);
		if(!r)r=window_safe_area_touch_event(seat,&touch,&fixture,
			EV_ABS,ABS_MT_POSITION_X,0);
		if(!r)r=window_safe_area_touch_event(seat,&touch,&fixture,
			EV_ABS,ABS_MT_POSITION_Y,0);
		if(!r)r=window_safe_area_touch_event(seat,&touch,&fixture,
			EV_SYN,SYN_REPORT,0);
		window_safe_area_check(!r&&!window_safe_area_has_touch_down(&fixture,largest->id),
			"the production seat rejects touch down in a rounded corner");
		window_safe_area_reset_events(&fixture);
		r=window_safe_area_touch_event(seat,&touch,&fixture,
			EV_ABS,ABS_MT_TRACKING_ID,-1);
		if(!r)r=window_safe_area_touch_event(seat,&touch,&fixture,
			EV_SYN,SYN_REPORT,0);
		if(!r)r=window_safe_area_touch_event(seat,&touch,&fixture,
			EV_ABS,ABS_MT_TRACKING_ID,2);
		if(!r)r=window_safe_area_touch_event(seat,&touch,&fixture,
			EV_ABS,ABS_MT_POSITION_X,6);
		if(!r)r=window_safe_area_touch_event(seat,&touch,&fixture,
			EV_ABS,ABS_MT_POSITION_Y,6);
		if(!r)r=window_safe_area_touch_event(seat,&touch,&fixture,
			EV_SYN,SYN_REPORT,0);
		window_safe_area_check(!r&&window_safe_area_has_touch_down(&fixture,largest->id),
			"the production seat routes touch down inside the safe rectangle");
	}

out:
	if(largest)(void)window_destroy(largest);
	if(full)(void)window_destroy(full);
	if(seat)(void)window_seat_destroy(seat);
	if(desktop)window_desktop_put(desktop);
	if(compositor){
		(void)window_compositor_commit(compositor);
		(void)window_compositor_destroy(compositor);
	}
	if(fixture.display.registered)(void)display_device_unregister(&fixture.display);
	free(fixture.output);
	log_debug(
		"Window safe-area self test done: %u passed, %u failed",
		window_safe_area_passed,window_safe_area_failed
	);
}

static int window_safe_area_driver_selftest(void){
	test_window_safe_area();
	return window_safe_area_failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	window_safe_area,"window-safe-area","window safe-area production self test",
	window_safe_area_driver_selftest,SELFTEST_DEFAULT
);
