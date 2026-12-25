/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-flush-deferral-selftest"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<kernel/interaction/display/display.h>
#include<kernel/video/window.h>
#include"../../video/window/window-private.h"

#define WINDOW_FLUSH_DEFERRAL_FAST_MS 500U

typedef struct window_flush_deferral_state{
	display_device display;
	display_mode mode;
	completion flushed;
}window_flush_deferral_state;

static unsigned window_flush_deferral_failures;

static int window_flush_deferral_flush(device*dev,const area*dirty){
	window_flush_deferral_state*state=dev?dev->data:NULL;
	if(unlikely(!state||!dirty))RET(EINVAL);
	complete(&state->flushed);
	return 0;
}

static const display_ops window_flush_deferral_ops={
	.flush=window_flush_deferral_flush,
};

static display_driver window_flush_deferral_driver={
	.driver={
		.id="window-flush-deferral-selftest",
		.name="Window flush deferral self test",
		.type=DRIVER_DISPLAY,
	},
	.ops=&window_flush_deferral_ops,
};

static void window_flush_deferral_check(bool valid,const char*message){
	if(valid)return;
	window_flush_deferral_failures++;
	log_error("FAIL: %s",message);
}

static void window_flush_deferral_busy(window_flush_deferral_state*state,bool busy){
	uintn_t flags=spinlock_lock_irqsave(&state->display.screen.lock);
	state->display.screen.flushing=busy;
	spinlock_unlock_irqrestore(&state->display.screen.lock,flags);
}

static int window_flush_deferral_selftest(void){
	uint8_t output[8]={0};
	window_flush_deferral_state state={
		.mode={
			.id=0,
			.width=2,
			.height=1,
			.stride=8,
			.buffer_length=8,
			.format=FORMAT_RGBA8888,
		},
	};
	device dev={
		.driver=&window_flush_deferral_driver.driver,
		.data=&state,
	};
	window_config config={
		.id=1,
		.width=2,
		.height=1,
		.format=FORMAT_RGBA8888,
		.opacity=255,
		.visible=true,
	};
	window_compositor*compositor=NULL;
	window*win=NULL;
	const area whole={{0,0},{2,1}};
	uint64_t started;
	int r;
	window_flush_deferral_failures=0;
	completion_init(&state.flushed,"window-flush-deferral");
	r=display_device_init(&state.display,&dev,output,sizeof(output),&state.mode,1,0);
	if(!r)r=window_compositor_create(&dev,&compositor);
	if(!r)r=window_create(compositor,&config,&win);
	if(!r)r=screen_fill_screen(window_get_screen(win),color_red);
	if(!r)r=window_compositor_commit(compositor);
	window_flush_deferral_check(!r,"a window on a free output presents");
	if(r)goto out;
	completion_reinit(&state.flushed);
	/* The window manager's thread asks for the flush: a busy output must not hold it. */
	window_flush_deferral_busy(&state,true);
	started=timer_read_milliseconds();
	r=window_refresh_transition(win,NULL);
	window_flush_deferral_check(!r&&timer_read_milliseconds()-started<WINDOW_FLUSH_DEFERRAL_FAST_MS,
		"a flush refused by a busy output returns at once");
	window_flush_deferral_check(wait_for_completion_timeout(&state.flushed,50)!=0,
		"nothing is flushed while the output stays busy");
	/* One event from the output, and the damage it refused goes out. */
	window_flush_deferral_busy(&state,false);
	display_compose_event(&state.display);
	window_flush_deferral_check(!wait_for_completion_timeout(&state.flushed,1000),
		"the refused damage is flushed as soon as the output has room");
	/* A present owed after a scene change waits the same way. */
	flush_work(&compositor->flush_work);
	completion_reinit(&state.flushed);
	r=screen_mark_dirty(&state.display.screen,&whole);
	window_flush_deferral_check(!r,"the scene changed on the output");
	window_flush_deferral_busy(&state,true);
	started=timer_read_milliseconds();
	window_present_pending(compositor);
	window_flush_deferral_check(timer_read_milliseconds()-started<WINDOW_FLUSH_DEFERRAL_FAST_MS,
		"a present refused by a busy output returns at once");
	window_flush_deferral_check(wait_for_completion_timeout(&state.flushed,50)!=0,
		"nothing is presented while the output stays busy");
	window_flush_deferral_busy(&state,false);
	display_compose_event(&state.display);
	window_flush_deferral_check(!wait_for_completion_timeout(&state.flushed,1000),
		"the owed present goes out as soon as the output has room");
	/* An output busy for longer than anybody waits: what it refused is still drawn, with no new caller. */
	flush_work(&compositor->flush_work);
	completion_reinit(&state.flushed);
	r=screen_mark_dirty(&state.display.screen,&whole);
	window_flush_deferral_busy(&state,true);
	window_present_pending(compositor);
	flush_work(&compositor->flush_work);
	window_flush_deferral_check(!r&&!compositor->present_pending&&wait_for_completion_timeout(&state.flushed,50)!=0,
		"the worker gives up on an output that stays busy");
	window_flush_deferral_busy(&state,false);
	display_compose_event(&state.display);
	window_flush_deferral_check(!wait_for_completion_timeout(&state.flushed,1000),
		"what it gave up on goes out once the output has room, with no new caller");
	/* A flush still waiting for the output ends with its compositor. */
	completion_reinit(&state.flushed);
	window_flush_deferral_busy(&state,true);
	r=window_refresh_transition(win,NULL);
	window_flush_deferral_check(!r,"a second refused flush is kept");
	window_flush_deferral_busy(&state,false);
	started=timer_read_milliseconds();
	r=window_destroy(win);
	win=NULL;
	if(!r)r=window_compositor_destroy(compositor);
	if(!r)compositor=NULL;
	window_flush_deferral_check(!r&&timer_read_milliseconds()-started<1000,
		"closing the compositor does not wait for a flush to give up");
out:
	if(win)(void)window_destroy(win);
	if(compositor)(void)window_compositor_destroy(compositor);
	if(state.display.registered)(void)display_device_unregister(&state.display);
	return window_flush_deferral_failures?EIO:r;
}

REGISTER_DRIVER_SELFTEST(
	window_flush_deferral,"window-flush-deferral","window flush deferral self test",
	window_flush_deferral_selftest,SELFTEST_DEFAULT
);
