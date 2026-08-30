/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "wallpaper.h"
#include <stdlib.h>

#define WALLPAPER_MAX_PIXELS (1280U*800U)

typedef struct wallpaper_rgb{
	uint8_t r;
	uint8_t g;
	uint8_t b;
}wallpaper_rgb;

static uint8_t *wallpaper_pixels;
static size_t wallpaper_capacity;
static lv_image_dsc_t wallpaper_dsc;
static uint32_t wallpaper_w;
static uint32_t wallpaper_h;
static int wallpaper_cached_kind=-1;
static uint32_t wallpaper_cached_w;
static uint32_t wallpaper_cached_h;

static uint8_t wallpaper_clamp_u8(int32_t value){
	if(value<0)return 0;
	if(value>255)return 255;
	return (uint8_t)value;
}

static wallpaper_rgb wallpaper_lerp(
	wallpaper_rgb a,wallpaper_rgb b,uint32_t t
){
	wallpaper_rgb out;
	uint32_t u=256U-t;
	out.r=(uint8_t)((a.r*u+b.r*t)>>8);
	out.g=(uint8_t)((a.g*u+b.g*t)>>8);
	out.b=(uint8_t)((a.b*u+b.b*t)>>8);
	return out;
}

static uint32_t wallpaper_blob(
	uint32_t x,uint32_t y,uint32_t cx,uint32_t cy,uint32_t radius
){
	int32_t dx=(int32_t)x-(int32_t)cx;
	int32_t dy=(int32_t)y-(int32_t)cy;
	uint32_t dist=(uint32_t)(dx*dx+dy*dy);
	uint32_t r2=radius*radius;
	if(!radius||dist>=r2)return 0;
	return ((r2-dist)<<8)/r2;
}

static shell_prefs_wallpaper wallpaper_resolve(
	shell_prefs_wallpaper wallpaper,shell_prefs_theme theme
){
	if(wallpaper!=SHELL_PREFS_WALLPAPER_AUTO)return wallpaper;
	if(theme==SHELL_PREFS_THEME_LIGHT)return SHELL_PREFS_WALLPAPER_MIST;
	if(theme==SHELL_PREFS_THEME_HIGH_CONTRAST)return SHELL_PREFS_WALLPAPER_SOLID;
	return SHELL_PREFS_WALLPAPER_AURORA;
}

static void wallpaper_palette(
	shell_prefs_wallpaper kind,wallpaper_rgb*top,wallpaper_rgb*bottom,
	wallpaper_rgb*blob_a,wallpaper_rgb*blob_b
){
	if(kind==SHELL_PREFS_WALLPAPER_MIST){
		*top=(wallpaper_rgb){236,232,224};
		*bottom=(wallpaper_rgb){196,214,228};
		*blob_a=(wallpaper_rgb){255,250,240};
		*blob_b=(wallpaper_rgb){170,200,220};
		return;
	}
	if(kind==SHELL_PREFS_WALLPAPER_DUSK){
		*top=(wallpaper_rgb){28,18,42};
		*bottom=(wallpaper_rgb){92,42,58};
		*blob_a=(wallpaper_rgb){220,110,70};
		*blob_b=(wallpaper_rgb){80,50,140};
		return;
	}
	*top=(wallpaper_rgb){10,18,36};
	*bottom=(wallpaper_rgb){22,58,92};
	*blob_a=(wallpaper_rgb){40,180,190};
	*blob_b=(wallpaper_rgb){90,70,200};
}

static void wallpaper_put(uint32_t x,uint32_t y,wallpaper_rgb color){
	uint16_t pix;
	uint8_t *p;
	pix=(uint16_t)(((color.r&0xf8)<<8)|((color.g&0xfc)<<3)|(color.b>>3));
	p=wallpaper_pixels+(y*wallpaper_w+x)*2U;
	p[0]=(uint8_t)pix;
	p[1]=(uint8_t)(pix>>8);
}

static int wallpaper_render(shell_prefs_wallpaper kind,uint32_t width,uint32_t height){
	wallpaper_rgb top,bottom,blob_a,blob_b;
	size_t bytes;
	uint32_t x,y;
	if(!width||!height)return -1;
	if((uint64_t)width*height>WALLPAPER_MAX_PIXELS){
		if(width>height){
			height=(uint32_t)(((uint64_t)height*1280U)/width);
			width=1280;
		}else{
			width=(uint32_t)(((uint64_t)width*800U)/height);
			height=800;
		}
		if(!width)width=1;
		if(!height)height=1;
	}
	bytes=(size_t)width*height*2U;
	if(bytes>wallpaper_capacity){
		uint8_t *next=realloc(wallpaper_pixels,bytes);
		if(!next)return -1;
		wallpaper_pixels=next;
		wallpaper_capacity=bytes;
	}
	wallpaper_w=width;
	wallpaper_h=height;
	wallpaper_palette(kind,&top,&bottom,&blob_a,&blob_b);
	for(y=0;y<height;y++){
		uint32_t vt=height>1?(y<<8)/(height-1):0;
		wallpaper_rgb row=wallpaper_lerp(top,bottom,vt);
		uint32_t cy0=height/3;
		uint32_t cy1=(height*2U)/3;
		uint32_t rad=height>width?height/2:width/2;
		if(rad<32)rad=32;
		for(x=0;x<width;x++){
			uint32_t ht=width>1?(x<<8)/(width-1):0;
			wallpaper_rgb color=wallpaper_lerp(row,blob_b,ht/5);
			uint32_t g0=wallpaper_blob(x,y,width/4,cy0,rad);
			uint32_t g1=wallpaper_blob(x,y,(width*3U)/4,cy1,rad);
			uint32_t n=(x*1664525U)^(y*1013904223U);
			int32_t dither=(int32_t)((n>>24)&7U)-3;
			color.r=wallpaper_clamp_u8(
				(int32_t)color.r+(int32_t)((g0*blob_a.r)>>8)+(int32_t)((g1*blob_b.r)>>9)+dither
			);
			color.g=wallpaper_clamp_u8(
				(int32_t)color.g+(int32_t)((g0*blob_a.g)>>8)+(int32_t)((g1*blob_b.g)>>9)+dither
			);
			color.b=wallpaper_clamp_u8(
				(int32_t)color.b+(int32_t)((g0*blob_a.b)>>8)+(int32_t)((g1*blob_b.b)>>9)+dither
			);
			wallpaper_put(x,y,color);
		}
	}
	wallpaper_dsc.header.magic=LV_IMAGE_HEADER_MAGIC;
	wallpaper_dsc.header.cf=LV_COLOR_FORMAT_RGB565;
	wallpaper_dsc.header.flags=0;
	wallpaper_dsc.header.w=(uint32_t)width;
	wallpaper_dsc.header.h=(uint32_t)height;
	wallpaper_dsc.header.stride=(uint16_t)(width*2U);
	wallpaper_dsc.header.reserved_2=0;
	wallpaper_dsc.data_size=(uint32_t)bytes;
	wallpaper_dsc.data=wallpaper_pixels;
	return 0;
}

const lv_image_dsc_t *shell_wallpaper_image(
	shell_prefs_wallpaper wallpaper,shell_prefs_theme theme,
	uint32_t width,uint32_t height
){
	shell_prefs_wallpaper kind=wallpaper_resolve(wallpaper,theme);
	if(kind==SHELL_PREFS_WALLPAPER_SOLID)return NULL;
	if(wallpaper_cached_kind==(int)kind&&
		wallpaper_cached_w==width&&wallpaper_cached_h==height&&
		wallpaper_dsc.data)
		return &wallpaper_dsc;
	if(wallpaper_render(kind,width,height)<0)return NULL;
	wallpaper_cached_kind=(int)kind;
	wallpaper_cached_w=width;
	wallpaper_cached_h=height;
	return &wallpaper_dsc;
}
