/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-desktop-present-selftest"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/interaction/display/display.h>
#include<kernel/video/window.h>

typedef struct window_desktop_present_state{
	display_device display;
	display_mode mode;
	unsigned flushes;
}window_desktop_present_state;

static unsigned window_desktop_present_failures;

static int window_desktop_present_flush(device*dev,const area*dirty){
	window_desktop_present_state*state=dev?dev->data:NULL;
	if(unlikely(!state||!dirty))RET(EINVAL);
	state->flushes++;
	return 0;
}

static const display_ops window_desktop_present_ops={
	.flush=window_desktop_present_flush,
};

static display_driver window_desktop_present_driver={
	.driver={
		.id="window-desktop-present-selftest",
		.name="Window desktop present self test",
		.type=DRIVER_DISPLAY,
	},
	.ops=&window_desktop_present_ops,
};

static void window_desktop_present_check(bool valid,const char*message){
	if(valid)return;
	window_desktop_present_failures++;
	log_error("FAIL: %s",message);
}

static bool window_desktop_present_pixel(const uint8_t*output,color value){
	uint8_t expected[4];
	if(color_gen_pixel(FORMAT_RGBA8888,value,expected)!=0)return false;
	return memcmp(output,expected,sizeof(expected))==0;
}

static int window_desktop_present_selftest(void){
	uint8_t output[8]={0};
	window_desktop_present_state state={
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
		.driver=&window_desktop_present_driver.driver,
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
	window_config second_config={
		.id=2,
		.width=2,
		.height=1,
		.format=FORMAT_RGBA8888,
		.opacity=255,
		.visible=true,
	};
	window_compositor*compositor=NULL;
	window_desktop*first_desktop=NULL,*second_desktop=NULL;
	window*first=NULL,*second=NULL;
	int r;
	window_desktop_present_failures=0;
	r=display_device_init(&state.display,&dev,output,sizeof(output),&state.mode,1,0);
	if(!r)r=window_compositor_create(&dev,&compositor);
	if(!r)r=window_compositor_active_desktop(compositor,&first_desktop);
	if(!r)r=window_desktop_create(compositor,2,&second_desktop);
	if(!r)r=window_create_on_desktop(first_desktop,&first_config,&first);
	if(!r)r=window_create_on_desktop(second_desktop,&second_config,&second);
	if(!r)r=screen_fill_screen(window_get_screen(first),color_red);
	if(!r)r=screen_fill_screen(window_get_screen(second),color_green);
	if(!r)r=window_compositor_commit(compositor);
	window_desktop_present_check(
		!r&&state.flushes==1&&window_desktop_present_pixel(output,color_red),
		"the initial active desktop presents its window"
	);
	if(!r)r=window_desktop_activate(second_desktop);
	window_desktop_present_check(
		!r&&state.flushes==2&&window_desktop_present_pixel(output,color_green),
		"desktop activation presents the new desktop without an extra commit"
	);
	if(!r)r=screen_fill_screen(&state.display.screen,color_red);
	if(!r)r=window_desktop_activate(second_desktop);
	window_desktop_present_check(
		!r&&state.flushes==3&&window_desktop_present_pixel(output,color_green),
		"repeated desktop activation retries pending presentation damage"
	);
	if(!r)r=window_desktop_activate(first_desktop);
	window_desktop_present_check(
		!r&&state.flushes==4&&window_desktop_present_pixel(output,color_red),
		"desktop reactivation restores its pixels immediately"
	);
	if(!r)r=window_set_desktop(first,second_desktop);
	/* An empty desktop scans out opaque black; color_black carries no alpha. */
	window_desktop_present_check(
		!r&&state.flushes==5&&window_desktop_present_pixel(output,color_gen_argb(0xFF,0x00,0x00,0x00)),
		"moving the final active window away clears the desktop immediately"
	);
	if(!r)r=screen_fill_screen(&state.display.screen,color_red);
	if(!r)r=window_set_desktop(first,second_desktop);
	window_desktop_present_check(
		!r&&state.flushes==6&&window_desktop_present_pixel(output,color_gen_argb(0xFF,0x00,0x00,0x00)),
		"repeated desktop assignment retries pending presentation damage"
	);
	if(second)(void)window_destroy(second);
	if(first)(void)window_destroy(first);
	if(second_desktop)(void)window_desktop_destroy(second_desktop);
	if(first_desktop)window_desktop_put(first_desktop);
	if(compositor){
		(void)window_compositor_commit(compositor);
		(void)window_compositor_destroy(compositor);
	}
	if(state.display.registered)(void)display_device_unregister(&state.display);
	return window_desktop_present_failures?EIO:r;
}

REGISTER_DRIVER_SELFTEST(
	window_desktop_present,"window-desktop-present","window desktop presentation self test",
	window_desktop_present_selftest,SELFTEST_DEFAULT
);
