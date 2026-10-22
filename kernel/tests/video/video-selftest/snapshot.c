/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"video-selftest-private.h"
#include"../../../video/window/window-private.h"

void test_window_snapshot(void){
	uint8_t output[32]={0};
	uint8_t preview[12];
	window_compositor*compositor=NULL;
	window*win=NULL;
	uint64_t frame=UINT64_MAX;
	display_test_state test={
		.modes={{
			.id=0,
			.width=4,
			.height=2,
			.stride=16,
			.buffer_length=32,
			.format=FORMAT_RGBA8888,
			.flags=DISPLAY_MODE_PREFERRED,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	window_config config={
		.id=WINDOW_ID_AUTO,
		.width=4,
		.height=2,
		.format=FORMAT_RGB888,
		.opacity=255,
		.visible=true,
	};
	static const uint8_t pixels[]={
		255,0,0, 0,255,0, 0,0,255, 255,255,255,
		0,255,255, 255,0,255, 255,255,0, 0,0,0,
	};
	memset(preview,0x5a,sizeof(preview));
	check(
		display_device_init(
			&test.display,&dev,output,sizeof(output),test.modes,1,0
		)==0&&window_compositor_create(&dev,&compositor)==0&&
			window_create(compositor,&config,&win)==0,
		"snapshot test creates a source window"
	);
	if(!win||!compositor){
		if(compositor)(void)window_compositor_destroy(compositor);
		display_test_release(&test.display);
		return;
	}
	memcpy(window_get_screen(win)->buffer,pixels,sizeof(pixels));
	check(
		window_surface_snapshot(
			win,preview,sizeof(preview),2,1,12,FORMAT_BGRA8888,&frame
		)==0&&frame==0&&
			preview[0]==0&&preview[1]==0&&preview[2]==255&&preview[3]==255&&
			preview[4]==255&&preview[5]==0&&preview[6]==0&&preview[7]==255&&
			preview[8]==0x5a&&preview[9]==0x5a&&preview[10]==0x5a&&preview[11]==0x5a,
		"window snapshots scale nearest-neighbor pixels into opaque BGRA without touching stride padding"
	);
	check(
		window_surface_snapshot(
			win,preview,sizeof(preview)-1U,2,1,12,FORMAT_BGRA8888,NULL
		)==ENOSPC&&!window_get_screen(win)->flushing,
		"window snapshots reject short output buffers without retaining the surface"
	);
	check(window_destroy(win)==0&&window_compositor_destroy(compositor)==0,
		"snapshot test releases its window and compositor");
	display_test_release(&test.display);
}
