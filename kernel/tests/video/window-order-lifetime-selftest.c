/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-order-lifetime-selftest"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/interaction/display/display.h>
#include<kernel/video/window.h>
#include"../../video/window/window-private.h"

typedef struct window_order_test_state{
	display_device display;
	display_mode mode;
	unsigned flushes;
}window_order_test_state;

typedef struct window_order_test_counters{
	int64_t top;
	int64_t bottom;
	uint64_t sequence;
}window_order_test_counters;

static unsigned window_order_test_failures;

static int window_order_test_flush(device*dev,const area*dirty){
	window_order_test_state*state=dev?dev->data:NULL;
	if(unlikely(!state||!dirty))RET(EINVAL);
	state->flushes++;
	return 0;
}

static const display_ops window_order_test_ops={
	.flush=window_order_test_flush,
};

static display_driver window_order_test_driver={
	.driver={
		.id="window-order-lifetime-selftest",
		.name="Window ordering lifetime self test",
		.type=DRIVER_DISPLAY,
	},
	.ops=&window_order_test_ops,
};

static void window_order_test_check(bool valid,const char*message){
	if(valid)return;
	window_order_test_failures++;
	log_error("FAIL: %s",message);
}

static window_order_test_counters window_order_test_read_counters(window_compositor*compositor){
	window_order_test_counters counters;
	uintn_t flags=spinlock_lock_irqsave(&compositor->lock);
	counters=(window_order_test_counters){
		.top=compositor->next_top_z,
		.bottom=compositor->next_bottom_z,
		.sequence=compositor->next_sequence,
	};
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return counters;
}

static void window_order_test_set_counters(
	window_compositor*compositor,int64_t top,int64_t bottom,uint64_t sequence
){
	uintn_t flags=spinlock_lock_irqsave(&compositor->lock);
	compositor->next_top_z=top;
	compositor->next_bottom_z=bottom;
	compositor->next_sequence=sequence;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
}

static void window_order_test_set_flushing(screen*scr,bool flushing){
	uintn_t flags=spinlock_lock_irqsave(&scr->lock);
	scr->flushing=flushing;
	spinlock_unlock_irqrestore(&scr->lock,flags);
}

static bool window_order_test_counters_equal(
	const window_order_test_counters*first,const window_order_test_counters*second
){
	return first->top==second->top&&first->bottom==second->bottom&&first->sequence==second->sequence;
}

static int window_order_lifetime_selftest(void){
	uint8_t output[8]={0};
	window_order_test_state state={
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
		.driver=&window_order_test_driver.driver,
		.data=&state,
	};
	window_config first_config={
		.id=1,
		.width=2,
		.height=1,
		.format=FORMAT_RGBA8888,
		.opacity=255,
		.visible=true,
	};
	window_config second_config=first_config;
	window_config third_config=first_config;
	window_config failed_config=first_config;
	window_order_test_counters before,after;
	window_compositor*compositor=NULL;
	window*first=NULL,*second=NULL,*third=NULL,*failed=NULL;
	window_info first_info,second_info;
	window_info hit;
	screen*layer_screen;
	int r;
	second_config.id=2;
	third_config.id=3;
	failed_config.id=99;
	window_order_test_failures=0;
	r=display_device_init(&state.display,&dev,output,sizeof(output),&state.mode,1,0);
	if(!r)r=window_compositor_create(&dev,&compositor);
	if(!r)r=window_create(compositor,&first_config,&first);
	if(!r)r=window_create(compositor,&second_config,&second);
	window_order_test_check(
		!r&&window_compositor_hit_test(compositor,0,0,&hit)==0&&hit.config.id==2,
		"new windows start above existing windows"
	);
	if(r||!first||!second)goto out;
	window_order_test_set_counters(
		compositor,(int64_t)INT32_MAX+1,(int64_t)INT32_MIN-1,UINT64_MAX
	);
	r=window_raise(first);
	window_order_test_check(
		!r&&window_compositor_hit_test(compositor,0,0,&hit)==0&&hit.config.id==1,
		"raising at exhausted z bounds compacts ordering and preserves the requested top window"
	);
	after=window_order_test_read_counters(compositor);
	window_order_test_set_counters(
		compositor,after.top,(int64_t)INT32_MIN-1,after.sequence
	);
	if(!r)r=window_lower(second);
	window_order_test_check(
		!r&&window_get_info(first,&first_info)==0&&window_get_info(second,&second_info)==0&&
		second_info.z<first_info.z&&window_compositor_hit_test(compositor,0,0,&hit)==0&&hit.config.id==1,
		"lowering at the bottom boundary compacts ordering without reversing the scene"
	);
	before=window_order_test_read_counters(compositor);
	layer_screen=display_layer_get_screen(second->layer);
	if(layer_screen)window_order_test_set_flushing(layer_screen,true);
	r=layer_screen?window_raise(second):ENODEV;
	if(layer_screen)window_order_test_set_flushing(layer_screen,false);
	display_put_screen(layer_screen);
	after=window_order_test_read_counters(compositor);
	window_order_test_check(
		r==EBUSY&&window_order_test_counters_equal(&before,&after),
		"a failed restack does not consume an ordering slot"
	);
	if(r==EBUSY)r=window_raise(second);
	after=window_order_test_read_counters(compositor);
	window_order_test_check(
		!r&&window_get_info(second,&second_info)==0&&second_info.z==before.top&&after.top==before.top+1,
		"a retried restack consumes exactly one ordering slot"
	);
	before=window_order_test_read_counters(compositor);
	window_order_test_set_flushing(&state.display.screen,true);
	r=window_create(compositor,&failed_config,&failed);
	window_order_test_set_flushing(&state.display.screen,false);
	after=window_order_test_read_counters(compositor);
	window_order_test_check(
		r==EBUSY&&!failed&&window_order_test_counters_equal(&before,&after),
		"a failed surface creation does not consume z or sequence values"
	);
	window_order_test_set_counters(compositor,after.top,after.bottom,UINT64_MAX);
	r=window_create(compositor,&third_config,&third);
	after=window_order_test_read_counters(compositor);
	window_order_test_check(
		!r&&third&&after.sequence==3&&third->sequence==2&&first->sequence!=second->sequence&&
		window_compositor_hit_test(compositor,0,0,&hit)==0&&hit.config.id==3,
		"sequence exhaustion compacts live windows before creating a new top window"
	);
	failed_config.input_ignore=true;
	failed_config.keyboard_focus_ignore=true;
	display_layer_info cursor_layer;
	r=window_set_modal(first,true);
	if(!r)r=window_create(compositor,&failed_config,&failed);
	window_order_test_check(!r&&failed&&display_layer_get_info(failed->layer,&cursor_layer)==0&&
		!cursor_layer.state.overlay&&window_get_info(failed,&second_info)==0&&
		second_info.z<INT32_MAX-1,"ordinary noInput creation stays below the modal");
	if(!r)r=window_raise(failed);
	window_order_test_check(!r&&window_get_info(failed,&second_info)==0&&second_info.z<INT32_MAX-1,
		"ordinary noInput raise stays below the modal");
	window_order_test_set_counters(compositor,(int64_t)INT32_MAX+1,INT32_MIN,UINT64_MAX);
	if(!r)r=window_raise(failed);
	window_order_test_check(!r&&window_get_info(first,&first_info)==0&&first_info.z==INT32_MAX-1&&
		window_get_info(failed,&second_info)==0&&second_info.z<first_info.z,
		"normalization preserves the modal above ordinary input-transparent windows");
	if(!r)r=window_set_cursor(failed,true);
	window_order_test_set_counters(compositor,(int64_t)INT32_MAX+1,INT32_MIN,UINT64_MAX);
	if(!r)r=window_raise(third);
	window_order_test_check(!r&&display_layer_get_info(failed->layer,&cursor_layer)==0&&cursor_layer.state.overlay&&
		window_get_info(failed,&second_info)==0&&second_info.z==INT32_MAX&&
		window_get_info(first,&first_info)==0&&first_info.z==INT32_MAX-1,
		"only the manager-granted cursor retains its reserved layer after normalization");
out:
	if(failed)(void)window_destroy(failed);
	if(third)(void)window_destroy(third);
	if(second)(void)window_destroy(second);
	if(first)(void)window_destroy(first);
	if(compositor){
		(void)window_compositor_commit(compositor);
		(void)window_compositor_destroy(compositor);
	}
	if(state.display.registered)(void)display_device_unregister(&state.display);
	return window_order_test_failures?EIO:r;
}

REGISTER_DRIVER_SELFTEST(
	window_order_lifetime,"window-order-lifetime","window ordering lifetime self test",
	window_order_lifetime_selftest,SELFTEST_DEFAULT
);
