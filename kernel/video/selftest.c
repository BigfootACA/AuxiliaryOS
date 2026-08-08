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
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/font.h>
#include<kernel/video/screen.h>
#include<kernel/video/console.h>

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
	screen scr={
		.buffer=storage+16,.buffer_size=64,
		.width=4,.height=4,.stride=16,.format=FORMAT_RGBA8888,
	};
	point edge={3,3},outside={4,0};
	area reversed={{3,3},{1,1}};
	area src={{0,0},{4,3}},dest={{0,1},{4,4}};
	bool moved=true;
	memset(storage,0xa5,sizeof(storage));
	check(screen_check(&scr)&&screen_clear(&scr)==0,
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
	screen scr={
		.buffer=buffer,.buffer_size=sizeof(buffer),
		.width=4,.height=4,.stride=16,.format=FORMAT_RGBA8888,
	};
	vconsole con={
		.screen=&scr,.char_width=1,.char_height=1,
		.cols_cnt=4,.rows_cnt=4,.cur_col=4,.scroll=SCROLL_LINE,
	};
	bool moved=true;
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

static void video_selftest_constructor(void){
	if(cmdline_lookup("driver_selftest")<0)return;
	passed=0,failed=0;
	log_info("=== video self test start ===");
	test_area();
	test_color();
	test_drawing();
	test_console_scroll();
	log_info("=== video self test done: %"FMT_S" passed, %"FMT_S" failed ===",
		passed,failed);
}

KERNEL_CONSTRUCTOR(video_selftest_constructor);
