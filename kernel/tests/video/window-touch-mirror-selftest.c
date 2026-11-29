/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Touch coordinates through the panel mirror and the output rotation
 * (docs/design/panel-input-binding.md section 4): controller to panel, panel
 * to scanout through the mirror, scanout to logical through the rotation.
 */

#define TAG "window-touch-mirror-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/input/input.h>
#include<kernel/tests/selftest.h>
#include<kernel/video/window.h>
#include"../../video/window/seat-private.h"

#define SCANOUT_W 800U
#define SCANOUT_H 600U
#define EVENTS 32U

typedef struct mirror_state{
	display_device display;
	window_seat_event events[EVENTS];
	size_t count;
}mirror_state;

static unsigned passed,failed;

static bool check(bool ok,const char*name){
	if(ok)passed++;
	else{failed++;log_error("FAIL: %s",name);}
	return ok;
}

static int mirror_flush(device*dev,const area*dirty){(void)dev;(void)dirty;return 0;}
static const display_ops mirror_ops={.flush=mirror_flush};
static display_driver mirror_driver={
	.driver={.id="window-touch-mirror-selftest",.name="touch mirror self test",.type=DRIVER_DISPLAY},
	.ops=&mirror_ops,
};

static void seat_event(window_seat*seat,const window_seat_event*event,void*data){
	mirror_state*state=data;
	(void)seat;
	if(state->count<EVENTS)state->events[state->count]=*event;
	state->count++;
}

static bool down_at(const mirror_state*state,int64_t x,int64_t y){
	for(size_t i=0;i<state->count&&i<EVENTS;i++)
		if(state->events[i].type==WINDOW_SEAT_EVENT_TOUCH_DOWN)
			return state->events[i].global_x==x&&state->events[i].global_y==y;
	return false;
}

static input_dev touch;

static int make_touch(void){
	memset(&touch,0,sizeof(touch));
	touch.name="touch-mirror-test";
	touch.kind=INPUT_DEVICE_TOUCHSCREEN;
	int r=input_set_capability(&touch,EV_KEY,BTN_TOUCH);
	if(!r)r=input_mt_init_slots(&touch,2,INPUT_MT_DIRECT);
	/* One controller unit per scanout pixel, so the expected points are exact. */
	if(!r)r=input_set_abs_params(&touch,ABS_MT_POSITION_X,0,SCANOUT_W-1,0,0,0);
	if(!r)r=input_set_abs_params(&touch,ABS_MT_POSITION_Y,0,SCANOUT_H-1,0,0,0);
	if(!r)r=input_register_device(&touch);
	return r;
}

static void route(window_seat*seat,unsigned type,unsigned code,int value){
	input_event_data event={.type=(uint16_t)type,.code=(uint16_t)code,.value=value};
	(void)window_seat_route_input(seat,&touch,&event);
}

static const display_mode mirror_mode={
	.width=SCANOUT_W,.height=SCANOUT_H,.stride=SCANOUT_W*4U,
	.buffer_length=SCANOUT_W*SCANOUT_H*4U,.format=FORMAT_RGBA8888,
};

/*
 * One output for every case. Its mirror is set directly between presses, its
 * rotation by a rotation override, and one window covers it either way up.
 */
typedef struct mirror_fixture{
	mirror_state*state;
	void*buffer;
	device dev;
	window_compositor*compositor;
	window_desktop*desktop;
	window_seat*seat;
	window*win;
}mirror_fixture;

static int fixture_create(mirror_fixture*f){
	memset(f,0,sizeof(*f));
	if(!(f->state=zalloc(sizeof(*f->state)))||!(f->buffer=zalloc(mirror_mode.buffer_length)))return ENOMEM;
	f->dev=(device){.driver=&mirror_driver.driver,.data=f->state};
	int r=display_device_init(&f->state->display,&f->dev,f->buffer,mirror_mode.buffer_length,&mirror_mode,1,0);
	window_config config={.id=1,.width=SCANOUT_W,.height=SCANOUT_W,
		.format=FORMAT_RGBA8888,.opacity=255,.visible=true};
	if(!r)r=window_compositor_create(&f->dev,&f->compositor);
	if(!r)r=window_compositor_active_desktop(f->compositor,&f->desktop);
	if(!r)r=window_create_on_desktop(f->desktop,&config,&f->win);
	if(!r)r=window_compositor_commit(f->compositor);
	if(!r)r=window_seat_create(f->compositor,seat_event,f->state,&f->seat);
	if(!r)r=window_seat_add_input(f->seat,&touch);
	return r;
}

static void fixture_destroy(mirror_fixture*f){
	if(f->seat)(void)window_seat_remove_input(f->seat,&touch);
	if(f->win)(void)window_destroy(f->win);
	if(f->seat)(void)window_seat_destroy(f->seat);
	if(f->compositor)(void)window_compositor_destroy(f->compositor);
	if(f->state&&f->state->display.registered){
		(void)display_set_rotation_override(&f->dev,false,0);
		(void)display_device_unregister(&f->state->display);
	}
	free(f->buffer);
	free(f->state);
}

/* One press and release at panel point (100, 50) with this rotation and mirror. */
static bool press(mirror_fixture*f,uint32_t rotation,bool mirror_x,bool mirror_y,int64_t x,int64_t y){
	f->state->display.mirror_x=mirror_x,f->state->display.mirror_y=mirror_y;
	if(display_set_rotation_override(&f->dev,true,rotation)){
		log_error("rotation %u: override refused",(unsigned)rotation);
		return false;
	}
	f->state->count=0;
	route(f->seat,EV_ABS,ABS_MT_SLOT,0);
	route(f->seat,EV_ABS,ABS_MT_TRACKING_ID,1);
	route(f->seat,EV_ABS,ABS_MT_POSITION_X,100);
	route(f->seat,EV_ABS,ABS_MT_POSITION_Y,50);
	route(f->seat,EV_KEY,BTN_TOUCH,1);
	route(f->seat,EV_SYN,SYN_REPORT,0);
	bool ok=down_at(f->state,x,y);
	if(!ok){
		log_error("rotation %u mirror %d/%d: %zu seat events",(unsigned)rotation,mirror_x,mirror_y,f->state->count);
		for(size_t i=0;i<f->state->count&&i<EVENTS;i++)
			if(f->state->events[i].type==WINDOW_SEAT_EVENT_TOUCH_DOWN)
				log_error("down at %lld,%lld, expected %lld,%lld",(long long)f->state->events[i].global_x,
					(long long)f->state->events[i].global_y,(long long)x,(long long)y);
	}
	route(f->seat,EV_ABS,ABS_MT_TRACKING_ID,-1);
	route(f->seat,EV_KEY,BTN_TOUCH,0);
	route(f->seat,EV_SYN,SYN_REPORT,0);
	return ok;
}

static int run_tests(void){
	/*
	 * The written table: panel point (100, 50) on an 800x600 scanout. The mirror
	 * makes it scanout (699, 50), (100, 549) or (699, 549); the rotation then
	 * maps the scanout point to the logical one.
	 */
	static const struct{uint32_t rotation;bool mx,my;int64_t x,y;}table[]={
		{0,false,false,100,50},{0,true,false,699,50},{0,false,true,100,549},{0,true,true,699,549},
		{90,false,false,50,699},{90,true,false,50,100},{90,false,true,549,699},{90,true,true,549,100},
		{180,false,false,699,549},{180,true,false,100,549},{180,false,true,699,50},{180,true,true,100,50},
		{270,false,false,549,100},{270,true,false,549,699},{270,false,true,50,100},{270,true,true,50,699},
	};
	mirror_fixture f;
	bool mx=false,my=false;
	passed=failed=0;
	if(!check(!make_touch(),"register the touch device"))return EIO;
	if(check(!fixture_create(&f),"create the output, its window and seat")){
		for(size_t i=0;i<sizeof(table)/sizeof(*table);i++){
			char name[96];
			snprintf(name,sizeof(name),"rotation %u, mirror x %d y %d lands at %lld,%lld",(unsigned)table[i].rotation,
				table[i].mx,table[i].my,(long long)table[i].x,(long long)table[i].y);
			check(press(&f,table[i].rotation,table[i].mx,table[i].my,table[i].x,table[i].y),name);
		}
		/* The mirror survives a rotation override and a new display_device_init(). */
		f.state->display.mirror_x=true,f.state->display.mirror_y=false;
		check(!display_set_rotation_override(&f.dev,true,90)&&!display_get_scanout_mirror(&f.dev,&mx,&my)&&mx&&!my,
			"a rotation override keeps the mirror");
	}
	fixture_destroy(&f);
	mirror_state*state=zalloc(sizeof(*state));
	void*buffer=zalloc(mirror_mode.buffer_length);
	if(check(state&&buffer,"allocate the persistence fixture")){
		device dev={.driver=&mirror_driver.driver,.data=state};
		state->display.mirror_y=true;
		check(!display_device_init(&state->display,&dev,buffer,mirror_mode.buffer_length,&mirror_mode,1,0)&&
			!display_get_scanout_mirror(&dev,&mx,&my)&&!mx&&my,"display_device_init() keeps the mirror");
		if(state->display.registered)(void)display_device_unregister(&state->display);
	}
	free(buffer);
	free(state);
	input_unregister_device(&touch);
	log_info("touch mirror self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(window_touch_mirror,"window-touch-mirror",
	"touch coordinates through the panel mirror and rotation",run_tests,SELFTEST_DEFAULT);
