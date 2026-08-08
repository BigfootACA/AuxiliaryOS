/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * In-memory video and framebuffer regression tests.
 */

#define TAG "video-test"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/log.h>
#include<kernel/cmdline.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/of.h>
#include<kernel/spinlock.h>
#include<kernel/driver.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/font.h>
#include<kernel/video/screen.h>
#include<kernel/video/console.h>
#include<kernel/video/window.h>
#include<kernel/driver/display.h>

static size_t passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++,log_debug("pass: %s",what);
	else failed++,log_error("FAIL: %s",what);
}

static bool near_channel(uint8_t actual,uint8_t expected){
	return actual>=expected-((expected>8)?8:expected)&&
		actual<=expected+((expected<247)?8:(255-expected));
}

static void test_area(void){
	uint64_t first=3,second=9;
	area reversed={{7,8},{2,3}};
	area left={{0,0},{2,2}},right={{2,0},{4,2}};
	point inside={1,1},edge={2,1};
	num_swap(&first,&second);
	check(first==9&&second==3,"coordinate values swap");
	check(area_get_width(&reversed)==5&&area_get_height(&reversed)==5&&
	      reversed.s.x==2&&reversed.s.y==3,
		"reversed half-open areas normalize");
	check(point_is_in_area(&inside,&left)&&!point_is_in_area(&edge,&left),
		"half-open point containment excludes the end coordinate");
	check(!area_is_cover_area(&left,&right),"touching areas do not overlap");
}

static void test_color(void){
	static const color_format formats[]={
		FORMAT_RGB565,FORMAT_BGR565,FORMAT_RGBA5551,FORMAT_BGRA5551,
		FORMAT_ARGB1555,FORMAT_ABGR1555,FORMAT_RGBA5658,FORMAT_BGRA5658,
		FORMAT_ARGB8565,FORMAT_ABGR8565,FORMAT_RGB888,FORMAT_BGR888,
		FORMAT_ARGB8888,FORMAT_ABGR8888,FORMAT_BGRA8888,FORMAT_RGBA8888,
		FORMAT_ARGB2101010,FORMAT_ABGR2101010,
		FORMAT_RGBA1010102,FORMAT_BGRA1010102,
	};
	color input=color_gen_argb(0x80,0xd3,0x75,0x2b),output;
	uint8_t packed[4],direct[8]={1,2,3,4,5,6,7,8},copy[8]={0};
	uint8_t rgba[4]={0x12,0x34,0x56,0x78},rgb[3]={0};
	uint8_t bitmap=0x80,pixels[4]={0};
	size_t size=0;
	bool ok=true;
	check(color_image_size(FORMAT_1BIT,9,1,&size)&&size==2,
		"one-bit image sizes round up to a whole byte");
	check(!color_image_size(FORMAT_ARGB8888,SIZE_MAX,2,&size),
		"image size multiplication overflow is rejected");
	check(color_convert(2,1,FORMAT_BGRA8888,direct,
	      FORMAT_BGRA8888,copy,NULL)==0&&!memcmp(direct,copy,sizeof(direct)),
		"same-format conversion copies every pixel");
	check(color_convert(1,1,FORMAT_RGBA8888,rgba,FORMAT_RGB888,rgb,NULL)==0&&
	      rgb[0]==0x12&&rgb[1]==0x34&&rgb[2]==0x56,
		"RGBA to RGB conversion drops the trailing alpha byte");
	check(color_convert(2,1,FORMAT_1BIT,&bitmap,FORMAT_BGR565,pixels,NULL)==0&&
	      (pixels[0]||pixels[1])&&!pixels[2]&&!pixels[3],
		"one-bit glyphs convert to 16-bit framebuffer pixels");
	for(size_t i=0;i<ARRAYLEN(formats);i++){
		memzero(packed,sizeof(packed)),output.value=0;
		if(color_convert(1,1,FORMAT_ARGB8888,&input,formats[i],packed,NULL)!=0||
		   color_convert(1,1,formats[i],packed,FORMAT_ARGB8888,&output,NULL)!=0||
		   !near_channel(output.red,input.red)||
		   !near_channel(output.green,input.green)||
		   !near_channel(output.blue,input.blue))ok=false;
	}
	check(ok,"all packed pixel formats preserve RGB channels");
}

static uint8_t*screen_pixel(screen*scr,size_t x,size_t y){
	return (uint8_t*)scr->buffer+y*scr->stride+x*4;
}

static bool guard_is(const uint8_t*guard,size_t size,uint8_t value){
	for(size_t i=0;i<size;i++)if(guard[i]!=value)return false;
	return true;
}

static void test_drawing(void){
	uint8_t storage[16+64+16],image[16]={
		1,2,3,4,5,6,7,8,
		9,10,11,12,13,14,15,16,
	};
	screen scr;
	point edge={3,3},outside={4,0};
	area reversed={{3,3},{1,1}};
	area src={{0,0},{4,3}},dest={{0,1},{4,4}};
	bool moved=true;
	memset(storage,0xa5,sizeof(storage));
	check(screen_init(&scr,storage+16,64,4,4,16,FORMAT_RGBA8888)==0&&
	      screen_check(&scr)&&screen_clear(&scr)==0,
		"a bounded in-memory screen validates and clears");
	check(guard_is(storage,16,0xa5)&&guard_is(storage+80,16,0xa5),
		"screen clear preserves framebuffer guards");
	check(screen_draw_image(&scr,&edge,FORMAT_RGBA8888,image,2,2,NULL)==0&&
	      !memcmp(screen_pixel(&scr,3,3),image,4),
		"image drawing clips at the right and bottom edges");
	check(screen_draw_image(&scr,&outside,FORMAT_RGBA8888,image,2,2,NULL)==ERANGE,
		"image drawing rejects an origin outside the framebuffer");
	check(screen_fill_block(&scr,&reversed,color_red)==0&&
	      screen_pixel(&scr,1,1)[0]==0xff&&screen_pixel(&scr,2,2)[0]==0xff,
		"reversed fill coordinates normalize without underflow");
	for(size_t y=0;y<4;y++)for(size_t x=0;x<4;x++){
		uint8_t*p=screen_pixel(&scr,x,y);
		p[0]=(uint8_t)(y+1),p[1]=p[2]=p[3]=0;
	}
	check(screen_move_block(&scr,&src,&dest)==0,
		"overlapping block movement succeeds without an allocation");
	for(size_t y=1;y<4;y++)for(size_t x=0;x<4;x++)
		if(screen_pixel(&scr,x,y)[0]!=y)moved=false;
	check(moved,"overlapping downward movement copies from the bottom");
	check(guard_is(storage,16,0xa5)&&guard_is(storage+80,16,0xa5),
		"drawing and movement preserve framebuffer guards");
	scr.buffer_size--;
	check(!screen_check(&scr),"screen validation rejects a short mapping");
}

static void test_console_scroll(void){
	uint8_t buffer[64];
	screen scr;
	vconsole con={
		.screen=&scr,.char_width=1,.char_height=1,
		.cols_cnt=4,.rows_cnt=4,.cur_col=4,.scroll=SCROLL_LINE,
	};
	bool moved=true;
	check(screen_init(&scr,buffer,sizeof(buffer),4,4,16,FORMAT_RGBA8888)==0,
		"console test screen initializes");
	screen_fill_screen(&scr,color_red);
	check(vconsole_update(&con)==0&&con.cur_col==0&&con.cur_row==1&&
	      screen_pixel(&scr,0,0)[0]==0xff&&screen_pixel(&scr,0,1)[0]==0,
		"line scrolling clears the next pixel row");
	for(size_t y=0;y<4;y++)for(size_t x=0;x<4;x++){
		uint8_t*p=screen_pixel(&scr,x,y);
		p[0]=(uint8_t)(y+1),p[1]=p[2]=p[3]=0;
	}
	con.scroll=SCROLL_MOVE,con.cur_col=0,con.cur_row=4;
	check(vconsole_scroll(&con)==0&&con.cur_row==3,
		"move scrolling advances a full-screen console");
	for(size_t y=0;y<3;y++)for(size_t x=0;x<4;x++)
		if(screen_pixel(&scr,x,y)[0]!=(uint8_t)(y+2))moved=false;
	for(size_t x=0;x<4;x++)if(screen_pixel(&scr,x,3)[0])moved=false;
	check(moved,"move scrolling copies all columns and clears the final row");
}

typedef struct display_test_state{
	display_device display;
	display_mode modes[3];
	area flushed;
	area composed;
	uint32_t layer_order[DISPLAY_MAX_LAYERS];
	const void*layer_buffers[DISPLAY_MAX_LAYERS];
	size_t composed_layers;
	unsigned set_calls;
	unsigned flush_calls;
	unsigned compose_calls;
	unsigned storage_changes;
	bool fail_flush;
	bool fail_compose;
}display_test_state;

static int display_test_set_mode(device*dev,const display_mode*mode){
	display_test_state*state=dev?dev->data:NULL;
	if(unlikely(!state||!mode))RET(EINVAL);
	state->set_calls++;
	return mode->id==2?EIO:0;
}

static int display_test_flush(device*dev,const area*dirty){
	display_test_state*state=dev?dev->data:NULL;
	if(unlikely(!state||!dirty))RET(EINVAL);
	state->flush_calls++,state->flushed=*dirty;
	return state->fail_flush?EIO:0;
}

static int display_test_compose(
	device*dev,const display_layer_view*layers,
	size_t layer_count,const area*dirty
){
	display_test_state*state=dev?dev->data:NULL;
	if(unlikely(!state||!dirty||layer_count>DISPLAY_MAX_LAYERS||
	   (layer_count&&!layers)))RET(EINVAL);
	state->compose_calls++,state->composed=*dirty;
	state->composed_layers=layer_count;
	for(size_t i=0;i<layer_count;i++){
		state->layer_order[i]=layers[i].info.id;
		state->layer_buffers[i]=layers[i].buffer;
	}
	return state->fail_compose?EIO:0;
}

static void display_test_storage_changed(
	display_layer*layer,const void*owner
){
	display_test_state*state=(display_test_state*)owner;
	(void)layer;
	if(state)state->storage_changes++;
}

static const display_ops display_test_ops={
	.set_mode=display_test_set_mode,
	.flush=display_test_flush,
};

static display_driver display_test_driver={
	.driver={.id="display-test",.name="Display self test",.type=DRIVER_DISPLAY},
	.ops=&display_test_ops,
};

static const display_ops display_hardware_test_ops={
	.compose=display_test_compose,
	.flush=display_test_flush,
};

static display_driver display_hardware_test_driver={
	.driver={.id="display-hw-test",.name="Display hardware self test",
	         .type=DRIVER_DISPLAY},
	.ops=&display_hardware_test_ops,
};

static void test_display_framework(void){
	uint8_t buffer[64];
	size_t index=SIZE_MAX,required=0;
	uint64_t generation;
	display_mode current,invalid={
		.width=4,.height=4,.stride=16,.buffer_length=63,
		.format=FORMAT_RGBA8888,
	};
	display_test_state state={
		.modes={
			{.id=0,.width=4,.height=4,.stride=16,.buffer_length=64,
			 .format=FORMAT_RGBA8888,.flags=DISPLAY_MODE_PREFERRED},
			{.id=1,.width=2,.height=2,.stride=8,.buffer_length=16,
			 .format=FORMAT_RGBA8888},
			{.id=2,.width=3,.height=2,.stride=12,.buffer_length=24,
			 .format=FORMAT_RGBA8888},
		},
	};
	device dev={.driver=&display_test_driver.driver,.data=&state};
	area first={{1,1},{2,2}},second={{0,0},{8,1}},dirty;
	screen short_screen;
	check(screen_init(&short_screen,buffer,63,4,4,16,FORMAT_RGBA8888)==ENOSPC&&
	      screen_required_size(4,4,15,FORMAT_RGBA8888,&required)==EINVAL&&
	      display_mode_required_size(&invalid,&required)==EINVAL,
		"stride and framebuffer length constraints are enforced");
	check(display_device_init(
		&state.display,&dev,buffer,sizeof(buffer),state.modes,3,0
	)==0&&display_mode_count(&dev)==3&&
	   display_mode_current(&dev,&index,&current)==0&&index==0&&current.id==0,
		"display mode enumeration reports the initial mode");
	check(screen_flush(&state.display.screen)==0&&state.flush_calls==1&&
	      state.flushed.s.x==0&&state.flushed.s.y==0&&
	      state.flushed.d.x==4&&state.flushed.d.y==4&&
	      !screen_get_dirty(&state.display.screen,NULL),
		"initial full-frame damage flushes and clears");
	check(screen_mark_dirty(&state.display.screen,&first)==0&&
	      screen_mark_dirty(&state.display.screen,&second)==0&&
	      screen_get_dirty(&state.display.screen,&dirty)&&
	      dirty.s.x==0&&dirty.s.y==0&&dirty.d.x==4&&dirty.d.y==2,
		"multiple dirty rectangles merge into one clipped region");
	state.fail_flush=true;
	check(screen_flush(&state.display.screen)==EIO&&
	      screen_get_dirty(&state.display.screen,&dirty)&&
	      dirty.s.x==0&&dirty.s.y==0&&dirty.d.x==4&&dirty.d.y==2,
		"failed refresh preserves pending damage");
	state.fail_flush=false;
	check(screen_flush(&state.display.screen)==0&&
	      !screen_get_dirty(&state.display.screen,NULL),
		"successful retry acknowledges pending damage");
	generation=state.display.screen.generation;
	check(display_mode_set(&dev,1)==0&&state.set_calls==1&&
	      display_mode_current(&dev,&index,&current)==0&&index==1&&
	      current.id==1&&state.display.screen.width==2&&
	      state.display.screen.generation==generation+1&&
	      screen_get_dirty(&state.display.screen,&dirty)&&
	      dirty.d.x==2&&dirty.d.y==2,
		"mode changes update geometry and damage the full frame");
	generation=state.display.screen.generation;
	check(display_mode_set(&dev,2)==EIO&&state.set_calls==2&&
	      display_mode_current(&dev,&index,&current)==0&&index==1&&
	      state.display.screen.generation==generation,
		"failed mode changes preserve the active mode");
	state.display.screen.flushing=true;
	check(display_mode_set(&dev,0)==EBUSY&&
	      screen_fill_block(&state.display.screen,&first,color_red)==EBUSY,
		"refresh state serializes mode changes and drawing");
	state.display.screen.flushing=false;
	check(display_refresh_area(&dev,&first)==0&&state.flush_calls==4&&
	      state.flushed.s.x==0&&state.flushed.s.y==0&&
	      state.flushed.d.x==2&&state.flushed.d.y==2,
		"device refresh consumes accumulated damage through unified ops");
}

static void test_display_software_layers(void){
	uint8_t output[64],base_buffer[48],top_buffer[16];
	display_layer*base=NULL,*top=NULL;
	display_layer_info info;
	display_layer_state state;
	display_test_state test={
		.modes={{
			.id=0,.width=4,.height=4,.stride=16,.buffer_length=64,
			.format=FORMAT_RGBA8888,.flags=DISPLAY_MODE_PREFERRED,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	area full={{0,0},{4,4}},pixel={{0,0},{1,1}},dirty;
	bool blended=true;
	for(size_t i=0;i<sizeof(base_buffer);i+=3)
		base_buffer[i]=0,base_buffer[i+1]=0,base_buffer[i+2]=255;
	for(size_t i=0;i<sizeof(top_buffer);i+=4)
		top_buffer[i]=255,top_buffer[i+1]=0,
		top_buffer[i+2]=0,top_buffer[i+3]=128;
	check(display_device_init(
		&test.display,&dev,output,sizeof(output),test.modes,1,0
	)==0&&display_layer_create(
		&dev,&base,1,base_buffer,sizeof(base_buffer),4,4,12,FORMAT_RGB888
	)==0&&display_layer_create(
		&dev,&top,2,top_buffer,sizeof(top_buffer),2,2,8,FORMAT_RGBA8888
	)==0&&display_layer_count(&dev)==2,
		"display layers validate and register independent surfaces");
	state=(display_layer_state){.x=1,.y=1,.z=1,.opacity=255,.visible=true};
	check(display_layer_set_state(top,&state)==0&&display_refresh(&dev)==0&&
	      test.compose_calls==0&&test.flush_calls==1,
		"framebuffer backends select the software compositor fallback");
	for(size_t y=0;y<4;y++)for(size_t x=0;x<4;x++){
		uint8_t*p=screen_pixel(&test.display.screen,x,y);
		if(x>=1&&x<3&&y>=1&&y<3){
			if(p[0]!=128||p[1]!=0||p[2]!=127||p[3]!=255)blended=false;
		}else if(p[0]!=0||p[1]!=0||p[2]!=255||p[3]!=255)blended=false;
	}
	check(blended,"software composition applies per-pixel source-over alpha");
	state.opacity=128;
	check(display_layer_set_state(top,&state)==0&&display_refresh(&dev)==0&&
	      screen_pixel(&test.display.screen,1,1)[0]==64&&
	      screen_pixel(&test.display.screen,1,1)[2]==191,
		"global layer opacity scales per-pixel alpha");
	state.visible=false;
	check(display_layer_set_state(top,&state)==0&&display_refresh(&dev)==0&&
	      screen_pixel(&test.display.screen,1,1)[0]==0&&
	      screen_pixel(&test.display.screen,1,1)[2]==255,
		"hiding a layer restores the lower layer");
	for(size_t i=0;i<sizeof(top_buffer);i+=4)
		top_buffer[i]=0,top_buffer[i+1]=255,
		top_buffer[i+2]=0,top_buffer[i+3]=255;
	check(screen_mark_dirty(display_layer_get_screen(top),&full)==0,
		"layer-local drawing damage is accepted and clipped");
	state=(display_layer_state){.x=-1,.y=0,.z=1,.opacity=255,.visible=true};
	check(display_layer_set_state(top,&state)==0&&display_refresh(&dev)==0&&
	      screen_pixel(&test.display.screen,0,0)[1]==255&&
	      screen_pixel(&test.display.screen,1,0)[2]==255,
		"negative layer positions clip source and destination coordinates");
	state.x=2,state.y=2;
	check(display_layer_set_state(top,&state)==0&&
	      screen_get_dirty(&test.display.screen,&dirty)&&
	      dirty.s.x==0&&dirty.s.y==0&&dirty.d.x==4&&dirty.d.y==4,
		"moving a layer damages both its old and new display bounds");
	check(display_refresh(&dev)==0&&
	      screen_pixel(&test.display.screen,0,0)[2]==255&&
	      screen_pixel(&test.display.screen,2,2)[1]==255,
		"moving a layer recomposes exposed and newly covered pixels");
	base_buffer[0]=255,base_buffer[1]=0,base_buffer[2]=0;
	check(screen_mark_dirty(display_layer_get_screen(base),&pixel)==0&&
	      display_layer_refresh(base)==0&&
	      screen_pixel(&test.display.screen,0,0)[0]==255,
		"flushing one layer translates local damage into display damage");
	base_buffer[0]=0,base_buffer[1]=255,base_buffer[2]=0;
	test.fail_flush=true;
	check(screen_mark_dirty(display_layer_get_screen(base),&pixel)==0&&
	      display_layer_refresh(base)==EIO&&
	      screen_get_dirty(display_layer_get_screen(base),NULL)&&
	      screen_get_dirty(&test.display.screen,NULL),
		"failed layer commits preserve source and output damage");
	test.fail_flush=false;
	check(display_refresh(&dev)==0&&
	      !screen_get_dirty(display_layer_get_screen(base),NULL)&&
	      screen_pixel(&test.display.screen,0,0)[1]==255,
		"a failed software composition commit can be retried");
	check(display_layer_get_info(top,&info)==0&&info.id==2&&
	      info.state.x==2&&info.state.y==2&&info.width==2&&info.height==2,
		"layer queries report geometry and composition state");
	check(display_layer_destroy(top)==0&&display_refresh(&dev)==0&&
	      display_layer_count(&dev)==1&&
	      screen_pixel(&test.display.screen,2,2)[2]==255,
		"removing a layer recomposes its previous bounds");
	check(display_layer_destroy(base)==0&&display_refresh(&dev)==0&&
	      display_layer_count(&dev)==0&&
	      screen_pixel(&test.display.screen,0,0)[0]==0&&
	      screen_pixel(&test.display.screen,0,0)[1]==0&&
	      screen_pixel(&test.display.screen,0,0)[2]==0,
		"an empty managed display composites an opaque black background");
}

static void test_display_hardware_layers(void){
	uint8_t output[64],first_buffer[4]={0},second_buffer[4]={0};
	display_layer*first=NULL,*second=NULL;
	display_layer_state state={.z=-1,.opacity=255,.visible=true};
	display_test_state test={
		.modes={{
			.id=0,.width=4,.height=4,.stride=16,.buffer_length=64,
			.format=FORMAT_RGBA8888,.flags=DISPLAY_MODE_PREFERRED,
		}},
	};
	device dev={.driver=&display_hardware_test_driver.driver,.data=&test};
	area one={{0,0},{1,1}};
	check(display_device_init(
		&test.display,&dev,output,sizeof(output),test.modes,1,0
	)==0&&display_layer_create(
		&dev,&first,7,first_buffer,sizeof(first_buffer),1,1,4,FORMAT_RGBA8888
	)==0&&display_layer_create(
		&dev,&second,8,second_buffer,sizeof(second_buffer),1,1,4,FORMAT_RGBA8888
	)==0&&display_refresh(&dev)==0&&test.compose_calls==1&&
	      test.composed_layers==2&&test.layer_order[0]==7&&test.layer_order[1]==8,
		"hardware composition receives stable creation order for equal z values");
	check(test.layer_buffers[0]==first_buffer&&test.layer_buffers[1]==second_buffer,
		"hardware composition consumes layer storage without a core copy");
	check(display_layer_set_state(second,&state)==0&&display_refresh(&dev)==0&&
	      test.layer_order[0]==8&&test.layer_order[1]==7,
		"hardware composition receives layers sorted from low to high z order");
	test.fail_compose=true;
	check(screen_mark_dirty(display_layer_get_screen(first),&one)==0&&
	      display_refresh(&dev)==EIO&&
	      screen_get_dirty(display_layer_get_screen(first),NULL)&&
	      screen_get_dirty(&test.display.screen,NULL),
		"failed hardware composition preserves all pending damage");
	test.fail_compose=false;
	check(display_refresh(&dev)==0&&
	      !screen_get_dirty(display_layer_get_screen(first),NULL),
		"hardware composition retries and acknowledges layer damage");
	check(display_layer_destroy(second)==0&&display_layer_destroy(first)==0,
		"hardware-backed layers unregister cleanly");
}

static void test_display_primary_scanout(void){
	uint8_t output[64]={0},fallback[64]={0},top_buffer[4]={0,255,0,255};
	display_layer*primary=NULL,*top=NULL;
	screen*primary_screen;
	display_layer_state primary_state={
		.z=INT32_MIN,.opacity=255,.visible=true,.opaque=true,
	};
	display_layer_state top_state={
		.x=0,.y=0,.z=0,.opacity=255,.visible=true,.opaque=true,
	};
	display_test_state test={
		.modes={{
			.id=0,.width=4,.height=4,.stride=16,.buffer_length=64,
			.format=FORMAT_RGBA8888,.flags=DISPLAY_MODE_PREFERRED,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	area pixel={{0,0},{1,1}};
	fallback[0]=255,fallback[3]=255;
	check(display_device_init(
		&test.display,&dev,output,sizeof(output),test.modes,1,0
	)==0&&display_layer_create_owned_primary(
		&dev,&primary,UINT32_MAX,fallback,sizeof(fallback),4,4,16,
		FORMAT_RGBA8888,&primary_state,&test,display_test_storage_changed
	)==0&&(primary_screen=display_layer_get_owned_screen(primary,&test))&&
	   primary_screen->buffer==output&&output[0]==255,
		"a sole software primary layer directly aliases scanout storage");
	output[0]=17;
	check(screen_mark_dirty(primary_screen,&pixel)==0&&
	      display_layer_refresh_owned(primary,&test)==0&&fallback[0]==255,
		"direct primary refresh avoids copying through fallback storage");
	check(display_layer_create_with_state(
		&dev,&top,1,top_buffer,sizeof(top_buffer),1,1,4,
		FORMAT_RGBA8888,&top_state
	)==0&&primary_screen->buffer==fallback&&fallback[0]==17&&
	   display_refresh(&dev)==0&&output[1]==255,
		"adding a software layer preserves the primary in composition storage");
	fallback[0]=42,fallback[1]=0,fallback[2]=0,fallback[3]=255;
	check(screen_mark_dirty(primary_screen,&pixel)==0&&display_refresh(&dev)==0,
		"software composition reads primary updates from fallback storage");
	check(display_layer_destroy(top)==0&&primary_screen->buffer==output&&
	      output[0]==42&&display_refresh(&dev)==0,
		"removing the final overlay restores direct primary scanout");
	check(test.storage_changes>=3,
		"primary storage transitions notify mapped clients");
	check(display_layer_destroy_owned(primary,&test)==0,
		"the direct primary layer unregisters cleanly");
}

static void test_display_owned_layer(void){
	uint8_t output[4]={0},surface[4]={255,0,0,0};
	display_layer*layer=NULL;
	display_layer_info info;
	display_layer_state state={
		.z=INT32_MIN,.opacity=255,.visible=true,.opaque=true,
	};
	display_test_state test={
		.modes={{
			.id=0,.width=1,.height=1,.stride=4,.buffer_length=4,
			.format=FORMAT_RGBA8888,.flags=DISPLAY_MODE_PREFERRED,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	int owner;
	check(display_device_init(
		&test.display,&dev,output,sizeof(output),test.modes,1,0
	)==0&&display_layer_create_owned_with_state(
		&dev,&layer,UINT32_MAX,surface,sizeof(surface),1,1,4,
		FORMAT_RGBA8888,&state,&owner
	)==0&&display_layer_get_info(layer,&info)==0&&
	   info.state.z==INT32_MIN&&info.state.opaque,
		"an owned layer registers at the requested bottom z order");
	check(display_layer_get_screen(layer)==NULL&&
	      display_layer_set_state(layer,&state)==EPERM&&
	      display_layer_refresh(layer)==EPERM&&
	      display_layer_destroy(layer)==EPERM,
		"an owned layer rejects mutation without its owner token");
	check(display_layer_get_owned_screen(layer,&owner)!=NULL&&
	      display_layer_refresh_owned(layer,&owner)==0&&
	      output[0]==255&&output[1]==0&&output[2]==0,
		"an opaque owned layer ignores its surface alpha while composing");
	check(display_layer_destroy_owned(layer,&owner)==0,
		"the owner token can release its exclusive layer");
}

static void test_window_compositor(void){
	uint8_t output[64];
	screen*bottom_screen,*top_screen,*resized_screen;
	window_compositor*compositor=NULL,*duplicate=NULL;
	window*bottom=NULL,*top=NULL,*duplicate_window=NULL;
	window_info info;
	display_test_state test={
		.modes={{
			.id=0,.width=4,.height=4,.stride=16,.buffer_length=64,
			.format=FORMAT_RGBA8888,.flags=DISPLAY_MODE_PREFERRED,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	window_config bottom_config={
		.id=WINDOW_ID_AUTO,.x=0,.y=0,.width=4,.height=4,
		.format=FORMAT_RGB888,.opacity=255,.visible=true,
	};
	window_config top_config={
		.id=42,.x=1,.y=1,.width=2,.height=2,
		.format=FORMAT_RGB888,.opacity=255,.visible=true,
	};
	area first={{0,0},{1,1}},third={{2,0},{3,1}},dirty;
	check(display_device_init(
		&test.display,&dev,output,sizeof(output),test.modes,1,0
	)==0&&window_compositor_create(&dev,&compositor)==0&&
	      window_compositor_create(&dev,&duplicate)==EEXIST&&!duplicate,
		"one kernel window compositor owns each display");
	check(window_create(compositor,&bottom_config,&bottom)==0&&
	      window_create(compositor,&top_config,&top)==0&&
	      window_compositor_count(compositor)==2&&
	      window_compositor_destroy(compositor)==EBUSY,
		"windows register with compositor lifetime protection");
	check(window_create(compositor,&top_config,&duplicate_window)==EEXIST&&
	      !duplicate_window,
		"window identifiers are unique within a compositor");
	bottom_screen=window_get_screen(bottom),top_screen=window_get_screen(top);
	check(bottom_screen&&top_screen&&
	      screen_fill_screen(bottom_screen,color_red)==0&&
	      screen_fill_screen(top_screen,color_green)==0&&
	      window_compositor_commit(compositor)==0&&
	      screen_pixel(&test.display.screen,0,0)[0]==255&&
	      screen_pixel(&test.display.screen,1,1)[1]==255,
		"window surfaces compose from bottom to top");
	check(window_compositor_hit_test(compositor,1,1,&info)==0&&info.config.id==42&&
	      window_compositor_hit_test(compositor,0,0,&info)==0&&info.config.id==1,
		"window hit testing follows visible stacking order");
	check(window_lower(top)==0&&window_compositor_commit(compositor)==0&&
	      screen_pixel(&test.display.screen,1,1)[0]==255&&
	      window_compositor_hit_test(compositor,1,1,&info)==0&&info.config.id==1,
		"lowering a window updates composition and hit testing");
	check(window_raise(top)==0&&window_set_opacity(top,128)==0&&
	      window_compositor_commit(compositor)==0&&
	      screen_pixel(&test.display.screen,1,1)[0]==127&&
	      screen_pixel(&test.display.screen,1,1)[1]==128,
		"raised windows apply global opacity");
	check(window_set_visible(top,false)==0&&window_compositor_commit(compositor)==0&&
	      screen_pixel(&test.display.screen,1,1)[0]==255&&
	      window_compositor_hit_test(compositor,1,1,&info)==0&&info.config.id==1,
		"hidden windows neither render nor receive hit tests");
	check(window_set_visible(top,true)==0&&window_set_opacity(top,255)==0&&
	      window_move(top,1,1)==0&&window_resize(top,3,1)==0&&
	      window_get_info(top,&info)==0&&info.config.width==3&&
	      info.config.height==1&&info.config.x==1&&info.config.y==1&&
	      window_get_screen(top)==top_screen&&
	      screen_get_dirty(&test.display.screen,&dirty)&&
	      dirty.s.x==1&&dirty.s.y==1&&dirty.d.x==4&&dirty.d.y==3,
		"window resize keeps the screen object and damages old and new bounds");
	resized_screen=window_get_screen(top);
	check(window_compositor_commit(compositor)==0&&
	      screen_pixel(&test.display.screen,1,1)[1]==255&&
	      screen_pixel(&test.display.screen,2,1)[1]==255&&
	      screen_pixel(&test.display.screen,3,1)[0]==0&&
	      screen_pixel(&test.display.screen,1,2)[0]==255,
		"window resize preserves overlapping pixels and restores exposed pixels");
	((uint8_t*)resized_screen->buffer)[6]=0;
	((uint8_t*)resized_screen->buffer)[7]=0;
	((uint8_t*)resized_screen->buffer)[8]=255;
	check(window_present(top,&third)==0&&
	      screen_pixel(&test.display.screen,3,1)[2]==255,
		"window present translates local damage and commits one surface");
	((uint8_t*)resized_screen->buffer)[0]=0;
	((uint8_t*)resized_screen->buffer)[1]=0;
	((uint8_t*)resized_screen->buffer)[2]=255;
	test.fail_flush=true;
	check(window_present(top,&first)==EIO&&screen_get_dirty(resized_screen,NULL),
		"failed window presentation preserves surface damage");
	test.fail_flush=false;
	check(window_compositor_commit(compositor)==0&&
	      !screen_get_dirty(resized_screen,NULL)&&
	      screen_pixel(&test.display.screen,1,1)[2]==255,
		"window compositor retries failed presentation");
	check(window_destroy(top)==0&&window_compositor_commit(compositor)==0&&
	      window_compositor_count(compositor)==1&&
	      screen_pixel(&test.display.screen,1,1)[0]==255,
		"destroying a window reveals the window below it");
	check(window_destroy(bottom)==0&&window_compositor_commit(compositor)==0&&
	      screen_pixel(&test.display.screen,0,0)[0]==0&&
	      screen_pixel(&test.display.screen,0,0)[1]==0&&
	      screen_pixel(&test.display.screen,0,0)[2]==0&&
	      window_compositor_destroy(compositor)==0,
		"destroying the final window clears and releases the compositor");
}

static void video_selftest_constructor(void){
	if(cmdline_lookup("driver_selftest")<0)return;
	passed=0,failed=0;
	log_info("=== video self test start ===");
	test_area();
	test_color();
	test_drawing();
	test_console_scroll();
	test_display_framework();
	test_display_software_layers();
	test_display_hardware_layers();
	test_display_primary_scanout();
	test_display_owned_layer();
	test_window_compositor();
	log_info("=== video self test done: %"FMT_S" passed, %"FMT_S" failed ===",
		passed,failed);
}

KERNEL_CONSTRUCTOR(video_selftest_constructor);
