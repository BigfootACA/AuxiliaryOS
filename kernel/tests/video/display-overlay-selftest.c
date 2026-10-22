/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "display-overlay-selftest"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/interaction/display/display.h>

typedef struct display_overlay_test_state{
	display_device display;
	display_mode mode;
	area flushed;
	unsigned flushes;
	bool fail_flush;
}display_overlay_test_state;

static unsigned display_overlay_test_failures;

static int display_overlay_test_flush(device*dev,const area*dirty){
	display_overlay_test_state*state=dev?dev->data:NULL;
	if(unlikely(!state||!dirty))RET(EINVAL);
	state->flushed=*dirty;
	state->flushes++;
	return state->fail_flush?EIO:0;
}

static const display_ops display_overlay_test_ops={
	.flush=display_overlay_test_flush,
};

static display_driver display_overlay_test_driver={
	.driver={
		.id="display-overlay-selftest",
		.name="Display overlay self test",
		.type=DRIVER_DISPLAY,
	},
	.ops=&display_overlay_test_ops,
};

static void display_overlay_test_check(bool valid,const char*message){
	if(valid)return;
	display_overlay_test_failures++;
	log_error("FAIL: %s",message);
}

static int display_overlay_test_fill(uint8_t*buffer,size_t pixels,color value){
	uint8_t encoded[4];
	CHKRET(color_gen_pixel(FORMAT_RGBA8888,value,encoded));
	for(size_t index=0;index<pixels;index++)memcpy(buffer+index*sizeof(encoded),encoded,sizeof(encoded));
	return 0;
}

static bool display_overlay_test_pixel(const uint8_t*output,size_t index,const uint8_t*expected){
	return memcmp(output+index*4U,expected,4)==0;
}

static int display_overlay_selftest(void){
	uint8_t output[16],base_buffer[16],lower_buffer[8],upper_buffer[8];
	display_layer*base=NULL,*lower=NULL,*upper=NULL;
	display_overlay_test_state state={
		.mode={
			.id=0,
			.width=4,
			.height=1,
			.stride=16,
			.buffer_length=16,
			.format=FORMAT_RGBA8888,
		},
	};
	device dev={
		.driver=&display_overlay_test_driver.driver,
		.data=&state,
	};
	display_layer_state base_state={
		.z=0,
		.opacity=255,
		.visible=true,
		.opaque=true,
	};
	display_layer_state lower_state={
		.x=1,
		.z=1,
		.opacity=255,
		.visible=true,
		.overlay=true,
	};
	display_layer_state upper_state={
		.x=2,
		.z=2,
		.opacity=255,
		.visible=true,
		.overlay=true,
	};
	area full={{0,0},{2,1}};
	uint8_t red[4],green[4],blue[4],yellow[4];
	int r;
	display_overlay_test_failures=0;
	/* Overlays blend by their alpha: color_red and its kind have none, and would vanish. */
	r=color_gen_pixel(FORMAT_RGBA8888,color_gen_argb(255,255,0,0),red);
	if(!r)r=color_gen_pixel(FORMAT_RGBA8888,color_gen_argb(255,0,255,0),green);
	if(!r)r=color_gen_pixel(FORMAT_RGBA8888,color_gen_argb(255,0,0,255),blue);
	if(!r)r=color_gen_pixel(FORMAT_RGBA8888,color_gen_argb(255,255,255,0),yellow);
	if(!r)r=display_overlay_test_fill(base_buffer,4,color_gen_argb(255,255,0,0));
	if(!r)r=display_overlay_test_fill(lower_buffer,2,color_gen_argb(255,0,255,0));
	if(!r)r=display_overlay_test_fill(upper_buffer,2,color_gen_argb(255,0,0,255));
	if(r)return r;
	memzero(output,sizeof(output));
	r=display_device_init(&state.display,&dev,output,sizeof(output),&state.mode,1,0);
	if(!r)r=display_layer_create_with_state(
		&dev,&base,1,base_buffer,sizeof(base_buffer),4,1,16,
		FORMAT_RGBA8888,&base_state
	);
	if(!r)r=display_layer_create_with_state(
		&dev,&lower,2,lower_buffer,sizeof(lower_buffer),2,1,8,
		FORMAT_RGBA8888,&lower_state
	);
	if(!r)r=display_layer_create_with_state(
		&dev,&upper,3,upper_buffer,sizeof(upper_buffer),2,1,8,
		FORMAT_RGBA8888,&upper_state
	);
	if(!r)r=display_refresh(&dev);
	display_overlay_test_check(
		!r&&display_overlay_test_pixel(output,0,red)&&
		display_overlay_test_pixel(output,1,green)&&
		display_overlay_test_pixel(output,2,blue)&&
		display_overlay_test_pixel(output,3,blue),
		"overlays initially compose in z order"
	);
	if(!r)r=display_overlay_move(lower,2,0);
	display_overlay_test_check(
		!r&&display_overlay_test_pixel(output,1,red)&&
		display_overlay_test_pixel(output,2,blue)&&
		display_overlay_test_pixel(output,3,blue)&&state.flushes==2&&
		state.flushed.s.x==1&&state.flushed.d.x==4,
		"moving a lower overlay preserves the overlapping upper overlay"
	);
	if(!r)r=display_overlay_test_fill(lower_buffer,2,color_gen_argb(255,255,255,0));
	if(!r){
		screen*lower_screen=display_layer_get_screen(lower);
		if(!lower_screen)r=ENODEV;
		else{
			r=screen_mark_dirty(lower_screen,&full);
			display_put_screen(lower_screen);
		}
	}
	if(!r)r=display_layer_refresh(lower);
	display_overlay_test_check(
		!r&&display_overlay_test_pixel(output,2,blue)&&
		display_overlay_test_pixel(output,3,blue)&&
		!display_overlay_test_pixel(output,2,yellow)&&state.flushes==3&&
		state.flushed.s.x==2&&state.flushed.d.x==4,
		"repainting a lower overlay preserves the overlapping upper overlay"
	);
	if(!r)r=display_overlay_move(upper,0,0);
	display_overlay_test_check(
		!r&&display_overlay_test_pixel(output,0,blue)&&
		display_overlay_test_pixel(output,1,blue)&&
		display_overlay_test_pixel(output,2,yellow)&&
		display_overlay_test_pixel(output,3,yellow)&&state.flushes==4&&
		state.flushed.s.x==0&&state.flushed.d.x==4,
		"moving the upper overlay restores old damage and reveals the lower overlay"
	);
	{
		uintn_t flags=spinlock_lock_irqsave(&state.display.overlay_lock);
		state.display.overlay_refreshing=true;
		spinlock_unlock_irqrestore(&state.display.overlay_lock,flags);
		display_overlay_test_check(
			display_device_unregister(&state.display)==EBUSY&&state.display.registered,
			"display teardown stays retryable while a peer overlay refresh is active"
		);
		flags=spinlock_lock_irqsave(&state.display.overlay_lock);
		state.display.overlay_refreshing=false;
		spinlock_unlock_irqrestore(&state.display.overlay_lock,flags);
	}
	state.display.unregistering=true;
	display_overlay_test_check(
		display_overlay_move(upper,0,0)==ENODEV,
		"layer operations stop when display teardown has started"
	);
	state.display.unregistering=false;
	{
		int destroy_result,move_result,retry_result;
		destroy_result=display_layer_destroy(upper);
		if(!destroy_result)upper=NULL;
		state.fail_flush=true;
		move_result=display_overlay_move(lower,1,0);
		state.fail_flush=false;
		display_overlay_test_check(
			!destroy_result&&move_result==EIO&&
				screen_get_dirty(&state.display.screen,NULL),
			"failed direct overlay flush requeues the affected output damage"
		);
		retry_result=display_refresh(&dev);
		display_overlay_test_check(
			!destroy_result&&retry_result==0&&
			display_overlay_test_pixel(output,0,red)&&
			display_overlay_test_pixel(output,1,yellow)&&
			display_overlay_test_pixel(output,2,yellow)&&
			display_overlay_test_pixel(output,3,red),
			"retrying a failed direct overlay flush restores the base scene"
		);
	}
	if(upper)(void)display_layer_destroy(upper);
	if(lower)(void)display_layer_destroy(lower);
	if(base)(void)display_layer_destroy(base);
	if(state.display.registered){
		(void)display_refresh(&dev);
		(void)display_device_unregister(&state.display);
	}
	return display_overlay_test_failures?EIO:r;
}

REGISTER_DRIVER_SELFTEST(
	display_overlay,"display-overlay","software overlay stacking self test",
	display_overlay_selftest,SELFTEST_DEFAULT
);
