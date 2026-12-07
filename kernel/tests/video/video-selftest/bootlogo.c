/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "video-selftest-private.h"
#include <kernel/video/bootlogo.h>

#ifdef CONFIG_FULL_SELFTEST

void test_bootlogo_handoff(void){
	uint8_t output[64];
	display_test_state state={
		.modes={{
			.id=0,.width=2,.height=2,.stride=8,.buffer_length=16,
			.format=FORMAT_BGRA8888,
		}},
	};
	device dev={.driver=&display_hardware_test_driver.driver,.data=&state};
	int r;
	r=display_device_init_private(
		&state.display,&dev,output,sizeof(output),state.modes,1,0
	);
	if(!r)r=bootlogo_test_handoff(&dev);
	check(!r&&!display_layer_count(&dev),
		"bootlogo retries an EBUSY layer after the compositor drain event");
	if(state.display.registered)(void)display_device_unregister(&state.display);
}

#endif
