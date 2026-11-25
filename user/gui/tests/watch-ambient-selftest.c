/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/watch-ambient.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static gui_watch_ambient_policy policy(void){
	return (gui_watch_ambient_policy){
		.width=240,.height=240,.scene_width=80,.scene_height=24,
		.update_period_ms=60000,.movement_period_ms=120000,
		.movement_step_px=5,.safe_inset_px=8,
	};
}

static void test_schedule(void){
	gui_watch_ambient_state state;
	gui_watch_ambient_event event;
	gui_watch_ambient_policy configured=policy();
	check(gui_watch_ambient_init(&state,&configured,1000)==0,
		"ambient policy accepts a bounded low-rate scene");
	check(gui_watch_ambient_tick(&state,1000,&event)==0&&event.update&&event.moved&&
		gui_watch_ambient_position_valid(&state,event.x,event.y),
		"the first tick emits a frame and a burn-in-safe position");
	check(gui_watch_ambient_tick(&state,59999,&event)==0&&!event.update&&!event.moved,
		"ambient coalesces work before its update deadline");
	check(gui_watch_ambient_tick(&state,61000,&event)==0&&event.update&&!event.moved,
		"the clock update remains bounded to the configured period");
	check(gui_watch_ambient_tick(&state,121000,&event)==0&&event.update&&event.moved&&
		gui_watch_ambient_position_valid(&state,event.x,event.y),
		"burn-in movement occurs only on its slower deadline and stays bounded");
}

static void test_negative(void){
	gui_watch_ambient_state state;
	gui_watch_ambient_event event;
	gui_watch_ambient_policy configured=policy();
	configured.update_period_ms=999;
	errno=0;
	check(gui_watch_ambient_init(&state,&configured,0)<0&&errno==EINVAL,
		"ambient rejects an update period faster than one hertz");
	configured=policy();
	configured.movement_period_ms=59999;
	errno=0;
	check(gui_watch_ambient_init(&state,&configured,0)<0&&errno==EINVAL,
		"ambient rejects movement more frequent than scene updates");
	configured=policy();
	configured.scene_width=240;
	configured.safe_inset_px=1;
	errno=0;
	check(gui_watch_ambient_init(&state,&configured,0)<0&&errno==EINVAL,
		"ambient rejects a scene without a safe placement range");
	configured=policy();
	check(gui_watch_ambient_init(&state,&configured,100)==0,
		"ambient accepts a valid policy after rejected configurations");
	errno=0;
	check(gui_watch_ambient_tick(&state,99,&event)<0&&errno==ESTALE,
		"ambient rejects a clock moving backwards");
	check(gui_watch_ambient_background_argb()==UINT32_C(0xff000000),
		"ambient exposes an opaque black background");
	check(!gui_watch_ambient_position_valid(NULL,0,0),
		"ambient rejects position checks without state");
}

int main(void){
	test_schedule();
	test_negative();
	if(failures){
		printf("gui watch ambient selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("gui watch ambient selftest: all checks passed");
	return 0;
}
