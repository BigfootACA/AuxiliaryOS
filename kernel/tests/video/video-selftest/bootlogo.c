/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "video-selftest-private.h"
#include <kernel/video/bootlogo.h>

#ifdef CONFIG_FULL_SELFTEST

static void test_bootlogo_case(unsigned mode,bool with_primary,const char*what){
	uint8_t output[64];
	uint8_t fallback[64];
	display_layer*primary=NULL;
	screen*primary_screen=NULL;
	display_layer_state primary_state={
		.z=INT32_MIN,.opacity=255,.visible=true,.opaque=true,
	};
	display_test_state state={
		.modes={{
			.id=0,.width=2,.height=2,.stride=8,.buffer_length=16,
			.format=FORMAT_BGRA8888,
		}},
	};
	device dev={
		.driver=(with_primary?&display_test_driver.driver:&display_hardware_test_driver.driver),
		.data=&state,
	};
	int r;
	r=display_device_init_private(
		&state.display,&dev,output,sizeof(output),state.modes,1,0
	);
	if(!r&&with_primary)r=display_layer_create_owned_primary(
		&dev,&primary,DISPLAY_LAYER_ID_AUTO,fallback,sizeof(fallback),2,2,8,
		FORMAT_BGRA8888,&primary_state,&state,display_test_storage_changed
	);
	if(!r&&with_primary){
		primary_screen=display_layer_get_owned_screen(primary,&state);
		if(!primary_screen||primary_screen->buffer!=output)r=EIO;
	}
	if(!r)r=bootlogo_test_handoff(&dev,mode);
	if(with_primary&&primary_screen&&primary_screen->buffer!=output)r=EIO;
	check(!r&&display_layer_count(&dev)==(with_primary?1:0),what);
	if(primary_screen)display_put_screen(primary_screen);
	if(primary)(void)display_layer_destroy_owned(primary,&state);
	if(state.display.registered)(void)display_device_unregister(&state.display);
}

void test_bootlogo_handoff(void){
	test_bootlogo_case(0,false,"bootlogo retries an EBUSY layer after the compositor drain event");
	test_bootlogo_case(1,false,"bootlogo keeps a drain event that races the retry arm");
	test_bootlogo_case(2,false,"bootlogo drains its layer when display removal is refused");
	test_bootlogo_case(3,false,"bootlogo waits on its release event during display removal");
	test_bootlogo_case(4,true,"bootlogo abort release restores the primary layer fast path");
	test_bootlogo_case(5,false,"bootlogo release survives completed display removal");
}

#endif
