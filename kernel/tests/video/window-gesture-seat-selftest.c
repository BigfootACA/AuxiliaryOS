/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-gesture-seat-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/input/input.h>
#include<kernel/time/timer.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<kernel/video/window.h>
#include"../../video/window/device-private.h"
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
	window_seat_event last_touch;
	bool have_last_touch;
	window_device*windowdev;
}window_gesture_state;

static unsigned window_gesture_failures;

typedef struct window_gesture_destroy_race{
	window_seat*seat;
	completion entered;
	completion destroy_started;
	completion destroyed;
	spinlock*lock;
	int result;
}window_gesture_destroy_race;

static window_gesture_destroy_race*window_gesture_destroy_active;

static void window_gesture_destroy_timer(ktimer*timer){
	window_gesture_destroy_race*race=window_gesture_destroy_active;
	uintn_t flags;
	(void)timer;
	if(!race)return;
	complete(&race->entered);
	(void)selftest_wait_completion(&race->destroy_started);
	flags=spinlock_lock_irqsave(race->lock);
	spinlock_unlock_irqrestore(race->lock,flags);
}

static int window_gesture_destroy_worker(void*data){
	window_gesture_destroy_race*race=data;
	(void)selftest_wait_completion(&race->entered);
	complete(&race->destroy_started);
	race->result=window_seat_destroy(race->seat);
	complete(&race->destroyed);
	return 0;
}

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
	state->have_last_touch=false;
	memzero(&state->last_touch,sizeof(state->last_touch));
	if(state->windowdev){
		window_client*client=state->windowdev->clients;
		for(;client;client=client->next)
			client->event_tail=client->event_count=0,client->event_overflow=false;
	}
}

static void window_gesture_event(
	window_seat*seat,const window_seat_event*event,void*data
){
	window_gesture_state*state=data;
	(void)seat;
	if(!state||!event)return;
	state->count++;
	if(event->type==WINDOW_SEAT_EVENT_TOUCH_DOWN&&event->gesture_target){
		state->last_touch=*event;
		state->have_last_touch=true;
	}
	if(state->windowdev)window_device_seat_event(seat,event,state->windowdev);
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
	static window_config focus_config={
		.id=2,
		.x=200,
		.width=200,
		.height=200,
		.format=FORMAT_RGBA8888,
		.opacity=255,
		.visible=true,
	};
	static window_seat_gesture_region region={.x=0,.y=0,.width=100,.height=WINDOW_GESTURE_HEIGHT};
	static window_device windowdev;
	static window_client app_client,manager_client,other_client;
	static window_seat_gesture_owner owner_a={.identity=&manager_client,.generation=1};
	static window_seat_gesture_owner owner_b={.identity=&other_client,.generation=2};
	static input_dev touch={
		.name="window-gesture-touch",
		.kind=INPUT_DEVICE_TOUCHSCREEN,
		.properties=INPUT_PROP_DIRECT,
	};
	static input_dev touch2={
		.name="window-gesture-touch-2",
		.kind=INPUT_DEVICE_TOUCHSCREEN,
		.properties=INPUT_PROP_DIRECT,
	};
	static input_dev hotplug_inputs[16];
	window_compositor*compositor=NULL;
	window_desktop*desktop=NULL;
	window_seat*seat=NULL;
	window*win=NULL;
	window*focus_win=NULL;
	void*buffer=NULL;
	int r=0;

	window_gesture_failures=0;
	memzero(&windowdev,sizeof(windowdev));
	window_client_init(&app_client,&windowdev);
	window_client_init(&manager_client,&windowdev);
	window_client_init(&other_client,&windowdev);
	app_client.listed=true,app_client.has_window=true,app_client.window_id=config.id;
	manager_client.listed=true,manager_client.manager=true;
	other_client.listed=true;
	app_client.next=&manager_client,manager_client.next=&other_client;
	windowdev.clients=&app_client;
	windowdev.manager=&manager_client;
	windowdev.gesture_generation=owner_a.generation;
	spinlock_init(&windowdev.clients_lock);
	state.windowdev=&windowdev;
	if(!(buffer=zalloc(state.mode.buffer_length)))return ENOMEM;
	if((r=display_device_init(
		&state.display,&dev,buffer,state.mode.buffer_length,&state.mode,1,0
	))!=0)goto out;
	if((r=window_compositor_create(&dev,&compositor))!=0)goto out;
	if((r=window_compositor_active_desktop(compositor,&desktop))!=0)goto out;
	if((r=window_create_on_desktop(desktop,&config,&win))!=0)goto out;
	if((r=window_create_on_desktop(desktop,&focus_config,&focus_win))!=0)goto out;
	if((r=window_compositor_commit(compositor))!=0)goto out;
	if((r=window_seat_create(compositor,window_gesture_event,&state,&seat))!=0)goto out;
	/* The scripted contacts advance the gesture clock explicitly. */
	seat->gesture_test_clock_ms=1;
	if((r=input_set_capability(&touch,EV_ABS,ABS_MT_SLOT))!=0)goto out;
	if((r=input_set_capability(&touch,EV_ABS,ABS_MT_TRACKING_ID))!=0)goto out;
	if((r=input_set_capability(&touch,EV_ABS,ABS_MT_POSITION_X))!=0)goto out;
	if((r=input_set_capability(&touch,EV_ABS,ABS_MT_POSITION_Y))!=0)goto out;
	if((r=input_set_abs_params(&touch,ABS_MT_SLOT,0,31,0,0,0))!=0)goto out;
	if((r=input_set_abs_params(&touch,ABS_MT_TRACKING_ID,0,65535,0,0,0))!=0)goto out;
	if((r=input_set_abs_params(&touch,ABS_MT_POSITION_X,0,WINDOW_GESTURE_WIDTH-1,0,0,0))!=0)goto out;
	if((r=input_set_abs_params(&touch,ABS_MT_POSITION_Y,0,WINDOW_GESTURE_HEIGHT-1,0,0,0))!=0)goto out;
	if((r=window_seat_add_input(seat,&touch))!=0)goto out;
	if((r=input_set_capability(&touch2,EV_ABS,ABS_MT_SLOT))!=0)goto out;
	if((r=input_set_capability(&touch2,EV_ABS,ABS_MT_TRACKING_ID))!=0)goto out;
	if((r=input_set_capability(&touch2,EV_ABS,ABS_MT_POSITION_X))!=0)goto out;
	if((r=input_set_capability(&touch2,EV_ABS,ABS_MT_POSITION_Y))!=0)goto out;
	if((r=input_set_abs_params(&touch2,ABS_MT_SLOT,0,31,0,0,0))!=0)goto out;
	if((r=input_set_abs_params(&touch2,ABS_MT_TRACKING_ID,0,65535,0,0,0))!=0)goto out;
	if((r=input_set_abs_params(&touch2,ABS_MT_POSITION_X,0,WINDOW_GESTURE_WIDTH-1,0,0,0))!=0)goto out;
	if((r=input_set_abs_params(&touch2,ABS_MT_POSITION_Y,0,WINDOW_GESTURE_HEIGHT-1,0,0,0))!=0)goto out;
	if((r=window_seat_add_input(seat,&touch2))!=0)goto out;
	window_gesture_check(
		window_seat_set_gesture_regions(seat,&region,1,false,&owner_b)==EPERM,
		"an impostor manager cannot install a region"
	);
	if((r=window_seat_set_gesture_owner(seat,&owner_a))!=0)goto out;
	window_gesture_reset(&state);
	(void)window_seat_set_gesture_regions(seat,&region,1,false,&owner_a);
	(void)window_gesture_contact(seat,&touch,0,6,20,200);
	(void)window_gesture_contact(seat,&touch2,0,7,80,200);
	window_gesture_check(
		state.begin==1&&state.update>=1&&state.reset==0&&seat->gesture.active,
		"a second touchscreen source extends the live gesture stream"
	);
	(void)window_gesture_contact(seat,&touch,0,-1,20,200);
	(void)window_gesture_contact(seat,&touch2,0,-1,80,200);
	(void)window_seat_resolve_gesture(seat,state.stream,false,&owner_a);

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
	window_gesture_check(
		app_client.event_count==0&&manager_client.event_count==1&&
		manager_client.events[manager_client.event_tail].type==WINDOW_EVENT_GESTURE,
		"candidate input is private to the current manager client"
	);
	r=window_gesture_contact(seat,&touch,0,-1,40,200);
	window_gesture_check(!r&&state.end==1&&state.up==0,"candidate holds UP for manager");
	window_gesture_check(
		!window_seat_resolve_gesture(seat,state.stream,true,&owner_a)&&!state.up&&
		!state.down&&app_client.event_count==0,
		"claim drops the retained prefix without replay to the app"
	);
	manager_client.event_tail=manager_client.event_count=0;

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
	window_gesture_check(
		app_client.event_count==2&&
		app_client.events[app_client.event_tail].type==WINDOW_EVENT_TOUCH_DOWN&&
		app_client.events[(app_client.event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE].type==WINDOW_EVENT_TOUCH_UP,
		"pass delivers one ordered DOWN and UP to the target app"
	);

	/* Dropping a target event after delivery must terminate that app stream. */
	window_gesture_reset(&state);
	(void)window_seat_set_gesture_regions(seat,&region,1,false,&owner_a);
	(void)window_gesture_contact(seat,&touch,0,16,20,200);
	uint64_t overflow_stream=state.stream;
	window_gesture_check(
		!window_seat_resolve_gesture(seat,overflow_stream,false,&owner_a)&&
			state.down==1&&state.have_last_touch,
		"overflow case delivers its initial DOWN before the drop"
	);
	{
		window_seat_event dropped=state.last_touch;
		dropped.type=WINDOW_SEAT_EVENT_TOUCH_MOTION;
		window_gesture_check(
			!window_seat_gesture_target_overflow(seat,&dropped)&&state.cancel==1&&
			!(seat->sources[0].gesture_replay_slots&BIT(0))&&
			!(seat->sources[0].gesture_quarantine_slots&BIT(0)),
			"target overflow emits a terminal cancel and clears replay quarantine"
		);
	}
	(void)window_gesture_contact(seat,&touch,0,-1,60,200);
	window_gesture_check(state.cancel==1&&state.up==0,
		"a post-overflow UP cannot extend the cancelled stream");

	/* The deadline path must replay once and terminate the manager stream before
	 * later motion or UP can be interpreted as a second system gesture. */
	window_gesture_reset(&state);
	window_gesture_reset(&state);
	(void)window_seat_set_gesture_owner(seat,&owner_a);
	(void)window_seat_set_gesture_regions(seat,&region,1,false,&owner_a);
	(void)window_gesture_contact(seat,&touch,0,15,20,200);
	window_gesture_check(state.begin==1&&app_client.event_count==0,
		"deadline candidate retains the initial contact");
	manager_client.event_tail=manager_client.event_count=0;
	other_client.event_tail=other_client.event_count=0;
	seat->gesture_test_clock_ms=seat->gesture.deadline_ms;
	window_seat_gesture_timer_fn(&seat->gesture_timer);
	bool manager_reset=false;
	for(unsigned index=0;index<manager_client.event_count;index++){
		unsigned position=(manager_client.event_tail+index)%WINDOW_EVENT_QUEUE_SIZE;
		if(manager_client.events[position].type==WINDOW_EVENT_GESTURE&&
			manager_client.events[position].gesture.kind==WINDOW_SEAT_GESTURE_RESET&&
			index+1U==manager_client.event_count)manager_reset=true;
	}
	window_gesture_check(state.reset==1&&app_client.event_count==1&&
		app_client.events[app_client.event_tail].type==WINDOW_EVENT_TOUCH_DOWN&&
		(app_client.events[app_client.event_tail].flags&WINDOW_EVENT_GESTURE_REPLAY)&&
		manager_reset,
		"deadline pass replays marked input and keeps a terminal manager reset");
	(void)window_gesture_contact(seat,&touch,0,-1,60,200);
	window_gesture_check(state.reset==1&&state.up==1,
		"motion and UP after deadline pass cannot create another manager action");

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
	windowdev.manager=&other_client;
	manager_client.manager=false,other_client.manager=true;
	windowdev.gesture_generation=owner_b.generation;
	/* The region mode survives a stream clear; pass-before-UP keeps one terminal. */
	(void)window_seat_set_gesture_owner(seat,&owner_b);
	(void)window_seat_set_gesture_regions(seat,&region,1,true,&owner_b);
	window_gesture_reset(&state);
	r=window_gesture_contact(seat,&touch,0,10,20,200);
	uint64_t provisional_before_up=state.stream;
	window_gesture_check(!r&&state.down==1,"provisional mode delivers its first DOWN");
	window_gesture_check(
		!window_seat_resolve_gesture(seat,provisional_before_up,false,&owner_b),
		"pass before UP succeeds for a provisional stream"
	);
	r=window_gesture_contact(seat,&touch,0,-1,20,200);
	(void)window_seat_get_state(seat,&seat_snapshot);
	window_gesture_check(!r&&state.up==1&&seat_snapshot.active_touches==0,
		"pass-before-UP delivers one UP and restores active touches");
	window_gesture_reset(&state);
	r=window_gesture_contact(seat,&touch,0,11,20,200);
	window_gesture_check(!r&&state.down==1,
		"provisional configuration remains active for the next stream");
	(void)window_gesture_contact(seat,&touch,0,-1,20,200);
	(void)window_seat_resolve_gesture(seat,state.stream,false,&owner_b);
	/* A slot reused after UP gets a fresh source-local contact generation. */
	(void)window_seat_set_gesture_regions(seat,&region,1,false,&owner_b);
	(void)window_gesture_contact(seat,&touch,0,13,20,200);
	uint64_t first_generation=seat->gesture.contact_generation[0];
	(void)window_gesture_contact(seat,&touch,0,-1,20,200);
	(void)window_gesture_contact(seat,&touch,0,14,20,200);
	window_gesture_check(first_generation!=seat->gesture.contact_generation[0],
		"slot reuse after UP advances the contact generation");
	(void)window_gesture_contact(seat,&touch,0,-1,20,200);
	(void)window_seat_resolve_gesture(seat,state.stream,false,&owner_b);
	/* A target change after the last UP still invalidates the retained prefix. */
	window_gesture_reset(&state);
	(void)window_seat_set_gesture_regions(seat,&region,1,false,&owner_b);
	r=window_gesture_contact(seat,&touch,0,12,20,200);
	uint64_t target_stale=state.stream;
	(void)window_gesture_contact(seat,&touch,0,-1,20,200);
	window_gesture_check(!r&&state.end==1,"target snapshot candidate reaches its UP");
	window_gesture_check(window_move(win,1,0)==0&&window_compositor_commit(compositor)==0,
		"target geometry can change while a prefix is retained");
	(void)window_seat_refresh(seat);
	window_gesture_check(state.reset==1,
		"target geometry change resets a stream after its last UP");
	r=window_seat_resolve_gesture(seat,target_stale,false,&owner_b);
	window_gesture_check(r==ESTALE||r==EPERM,
		"a reset target prefix cannot be replayed");
	(void)window_move(win,0,0);
	(void)window_compositor_commit(compositor);
	(void)window_seat_set_gesture_owner(seat,&owner_b);
	(void)window_seat_set_gesture_regions(seat,NULL,0,false,&owner_b);
	window_gesture_reset(&state);
	window_gesture_check(window_seat_remove_input(seat,&touch)==0,
		"direct pen source detaches cleanly");
	touch.kind=INPUT_DEVICE_TABLET;
	window_gesture_check(window_seat_add_input(seat,&touch)==0,
		"direct pen source can be registered");
	(void)window_seat_set_gesture_regions(seat,&region,1,false,&owner_b);
	window_gesture_reset(&state);
	(void)window_gesture_contact(seat,&touch,0,9,20,200);
	window_gesture_check(state.down==1&&state.begin==0,
		"pen contacts bypass the finger gesture gate");
	(void)window_gesture_contact(seat,&touch,0,-1,20,200);
	window_gesture_check(state.up==1,"pen contacts retain direct UP delivery");
	(void)window_seat_set_gesture_regions(seat,NULL,0,false,&owner_b);
	(void)window_seat_remove_input(seat,&touch);
	touch.kind=INPUT_DEVICE_TOUCHSCREEN;
	(void)window_seat_add_input(seat,&touch);

	window_gesture_reset(&state);
	(void)window_seat_set_gesture_owner(seat,&owner_b);
	(void)window_seat_set_gesture_regions(seat,&region,1,false,&owner_b);
	(void)window_gesture_contact(seat,&touch,0,17,20,200);
	uint64_t retained_pass=state.stream;
	window_gesture_check(
		!window_seat_resolve_gesture(seat,retained_pass,false,&owner_b)&&
			(seat->sources[0].gesture_replay_slots&BIT(0)),
		"a passed touch keeps its replay fence until its terminal UP"
	);
	window_gesture_reset(&state);
	(void)window_gesture_contact(seat,&touch,1,18,20,200);
	window_gesture_check(state.begin==1,"a second slot starts a separate candidate");
	window_gesture_check(
		window_seat_set_gesture_regions(seat,&region,1,false,&owner_b)==0&&
			(seat->sources[0].gesture_replay_slots&BIT(0)),
		"reset preserves another live touch replay ownership"
	);
	(void)window_gesture_contact(seat,&touch,0,-1,20,200);
	window_gesture_check(
		!(seat->sources[0].gesture_replay_slots&BIT(0)),
		"the preserved replay fence clears on that touch's terminal UP"
	);
	(void)window_gesture_contact(seat,&touch,1,-1,20,200);
	window_gesture_reset(&state);
	(void)window_seat_set_gesture_owner(seat,&owner_a);
	(void)window_seat_set_gesture_regions(seat,&region,1,false,&owner_a);
	(void)window_gesture_contact(seat,&touch,0,19,20,200);
	uint64_t focus_stale=state.stream;
	{
		unsigned int focus_resets = state.reset;
		int focus_clear,focus_result;
		window_gesture_check(focus_stale&&seat->gesture.active,
			"focus test starts an active gesture candidate");
		focus_clear=window_seat_clear_keyboard_focus(seat);
		window_gesture_check(
			state.reset == focus_resets + 1U,
			"focus change emits a terminal reset before stale resolution"
		);
		focus_result=window_seat_resolve_gesture(seat,focus_stale,true,&owner_a);
		window_gesture_check(
			focus_clear==0||focus_clear==EOVERFLOW,
			"focus clear completes before stale gesture resolution"
		);
		window_gesture_check(
			focus_result==ESTALE||focus_result==EPERM,
			"focus change terminates a live gesture before its owner can resolve it"
		);
	}
	(void)window_gesture_contact(seat,&touch,0,-1,20,200);
	window_gesture_reset(&state);
	r=window_gesture_contact(seat,&touch,0,5,20,200);
	window_gesture_check(!r&&state.begin==1,"reset case starts a candidate");
	/* Model a queued event left behind by the reset source. */
	seat->sources[0].gesture_replay_slots = BIT(0);
	seat->sources[0].gesture_quarantine_slots = BIT(0);
	r=window_gesture_route(seat,&touch,EV_SYN,SYN_DROPPED,0);
	window_gesture_check(!r&&state.reset==1&&state.up==0,"SYN_DROPPED resets without replay");
	window_gesture_check(
		!seat->sources[0].gesture_replay_slots&&
		!seat->sources[0].gesture_quarantine_slots,
		"input reset clears replay and quarantine state"
	);

	window_gesture_check(
		window_seat_set_gesture_regions(seat,NULL,WINDOW_SEAT_GESTURE_MAX_REGIONS+1U,false,&owner_b)==EINVAL,
		"more than 32 regions are rejected"
	);
	region.width=0;
	window_gesture_check(
		window_seat_set_gesture_regions(seat,&region,1,false,&owner_b)==EINVAL,
		"zero-area regions are rejected"
	);
	region.width=100;
	/* Growing the source table must revoke a stream before its old array dies. */
	(void)window_seat_remove_input(seat,&touch2);
	(void)window_seat_set_gesture_owner(seat,&owner_b);
	(void)window_seat_set_gesture_regions(seat,&region,1,false,&owner_b);
	for(unsigned index=0;index<15;index++){
		hotplug_inputs[index].kind=INPUT_DEVICE_GENERIC;
		(void)window_seat_add_input(seat,&hotplug_inputs[index]);
	}
	window_gesture_reset(&state);
	(void)window_gesture_contact(seat,&touch,0,17,20,200);
	window_gesture_check(seat->gesture.active,
		"source-table growth test starts an active gesture");
	hotplug_inputs[15].kind=INPUT_DEVICE_GENERIC;
	(void)window_seat_add_input(seat,&hotplug_inputs[15]);
	window_gesture_check(!seat->gesture.active&&state.reset==1,
		"the seat keeps the gesture source alive when the input table grows");
	for(unsigned index=0;index<16;index++)
		(void)window_seat_remove_input(seat,&hotplug_inputs[index]);
	(void)window_gesture_contact(seat,&touch,0,-1,20,200);
	(void)window_seat_set_keyboard_focus(seat,win);
	(void)window_seat_set_gesture_regions(seat,&region,1,false,&owner_b);
	(void)window_gesture_contact(seat,&touch,0,20,20,200);
	uint64_t focus_stream=state.stream;
	window_gesture_check(window_seat_clear_keyboard_focus(seat)==0&&
		!seat->gesture.active,
		"focus loss immediately resets the candidate stream");
	window_gesture_check(window_seat_resolve_gesture(seat,focus_stream,true,&owner_b)==ESTALE,
		"focus change revokes an unresolved gesture before the next input");
	(void)window_gesture_contact(seat,&touch,0,-1,20,200);

	window_gesture_check(window_seat_remove_input(seat,&touch)==0,"touch source detaches cleanly");
	(void)window_seat_add_input(seat,&touch);
	{
		static input_dev expansion[16];
		memzero(expansion,sizeof(expansion));
		(void)window_seat_set_gesture_owner(seat,&owner_b);
		(void)window_seat_set_gesture_regions(seat,&region,1,false,&owner_b);
		(void)window_gesture_contact(seat,&touch,0,20,20,200);
		for(unsigned index=0;index<ARRAY_SIZE(expansion);index++){
			expansion[index].kind=INPUT_DEVICE_BUTTONS;
			window_gesture_check(
				window_seat_add_input(seat,&expansion[index])==0,
				"input expansion accepts the next source while a gesture is live"
			);
		}
		window_gesture_check(
			!seat->gesture.active&&seat->source_capacity>=32U,
			"source-table expansion terminates a live gesture before moving storage"
		);
		for(unsigned index=0;index<ARRAY_SIZE(expansion);index++)
			(void)window_seat_remove_input(seat,&expansion[index]);
		(void)window_gesture_contact(seat,&touch,0,-1,20,200);
	}
	{
		window_gesture_destroy_race race={.seat=seat,.lock=&compositor->lock};
		task*worker;
		completion_init(&race.entered,"gesture-destroy-timer-entered");
		completion_init(&race.destroy_started,"gesture-destroy-worker-started");
		completion_init(&race.destroyed,"gesture-destroy-worker-done");
		worker=task_create_kernel_ex(
			"gesture-destroy-worker",window_gesture_destroy_worker,&race,
			TASK_PRIORITY_HIGHEST,false
		);
		if(!worker){
			r=ENOMEM;
			goto out;
		}
		r=task_start(worker);
		if(r){
			task_free(worker);
			goto out;
		}
		window_gesture_destroy_active=&race;
		seat->gesture_timer.fn=window_gesture_destroy_timer;
		ktimer_arm(&seat->gesture_timer,timer_read_milliseconds());
		window_gesture_check(
			!selftest_wait_completion(&race.destroyed)&&race.result==0,
			"seat destroy completes while the timer callback takes the compositor lock"
		);
		(void)task_join(worker,NULL);
		if(!race.result)seat=NULL;
		else ktimer_cancel(&seat->gesture_timer);
		window_gesture_destroy_active=NULL;
	}
	out:
	if(win)(void)window_destroy(win);
	if(focus_win)(void)window_destroy(focus_win);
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
