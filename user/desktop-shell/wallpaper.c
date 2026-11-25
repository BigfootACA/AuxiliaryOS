/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "wallpaper.h"
#include <errno.h>
#include <stdlib.h>

typedef struct wallpaper_rgb{
	uint8_t r;
	uint8_t g;
	uint8_t b;
}wallpaper_rgb;

static uint8_t *wallpaper_pixels;
static size_t wallpaper_capacity;
static lv_image_dsc_t wallpaper_dsc;
static uint32_t wallpaper_w;
static int wallpaper_cached_kind=-1;
static uint32_t wallpaper_cached_w;
static uint32_t wallpaper_cached_h;
static uint64_t wallpaper_cached_frame;

int shell_wallpaper_apply_service_state(
	shell_prefs*prefs,bool image,shell_prefs_wallpaper preset
){
	if(!prefs||preset<SHELL_PREFS_WALLPAPER_AUTO||
		preset>SHELL_PREFS_WALLPAPER_LIVE){errno=EINVAL;return -1;}
	prefs->wallpaper=image?SHELL_PREFS_WALLPAPER_AUTO:preset;
	return 0;
}

bool shell_wallpaper_power_save(
	bool battery_present,bool charging,uint32_t percent
){
	return battery_present&&!charging&&percent<=20U;
}

void shell_wallpaper_event_handle(
	int*state_watch,int*events_watch,bool*wallpaper_due,
	const ipcbus_message*message
){
	if(!message)return;
	if(message->type==IPCBUS_MSG_EVENT||message->type==IPCBUS_MSG_CHANGED||
		message->type==IPCBUS_MSG_UP||message->type==IPCBUS_MSG_LOST||
		message->type==IPCBUS_MSG_HANGUP){
		if(wallpaper_due)*wallpaper_due=true;
	}
	if(message->type==IPCBUS_MSG_HANGUP){
		if(state_watch&&*state_watch>=0)(void)ipcbus_close(*state_watch);
		if(events_watch&&*events_watch>=0)(void)ipcbus_close(*events_watch);
		if(state_watch)*state_watch=-1;
		if(events_watch)*events_watch=-1;
	}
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
	int64_t dx=(int64_t)x-cx;
	int64_t dy=(int64_t)y-cy;
	uint64_t distance=(uint64_t)(dx*dx+dy*dy);
	uint64_t radius_squared=(uint64_t)radius*radius;
	if(!radius||distance>=radius_squared)return 0;
	return (uint32_t)(((radius_squared-distance)<<8)/radius_squared);
}

static shell_prefs_wallpaper wallpaper_resolve(
	shell_prefs_wallpaper wallpaper,shell_prefs_theme theme
){
	if(wallpaper!=SHELL_PREFS_WALLPAPER_AUTO)return wallpaper;
	if(theme==SHELL_PREFS_THEME_LIGHT)return SHELL_PREFS_WALLPAPER_MIST;
	if(theme==SHELL_PREFS_THEME_HIGH_CONTRAST)return SHELL_PREFS_WALLPAPER_SOLID;
	/* Keep chrome readable while giving the desktop a restrained depth cue. */
	return SHELL_PREFS_WALLPAPER_AURORA;
}

static void wallpaper_palette(
	shell_prefs_wallpaper kind,wallpaper_rgb*top,wallpaper_rgb*bottom,
	wallpaper_rgb*glow_a,wallpaper_rgb*glow_b
){
	if(kind==SHELL_PREFS_WALLPAPER_MIST){
		*top=(wallpaper_rgb){238,244,249};
		*bottom=(wallpaper_rgb){198,216,232};
		*glow_a=(wallpaper_rgb){255,255,255};
		*glow_b=(wallpaper_rgb){150,198,222};
		return;
	}
	if(kind==SHELL_PREFS_WALLPAPER_DUSK){
		*top=(wallpaper_rgb){25,24,32};
		*bottom=(wallpaper_rgb){47,42,51};
		*glow_a=(wallpaper_rgb){82,58,68};
		*glow_b=(wallpaper_rgb){57,57,83};
		return;
	}
	*top=(wallpaper_rgb){18,24,33};
	*bottom=(wallpaper_rgb){29,40,56};
	*glow_a=(wallpaper_rgb){24,100,125};
	*glow_b=(wallpaper_rgb){65,53,126};
}

static void wallpaper_put(uint32_t x,uint32_t y,wallpaper_rgb color){
	uint8_t *p;
	p=wallpaper_pixels+((size_t)y*wallpaper_w+x)*4U;
	p[0]=color.b;
	p[1]=color.g;
	p[2]=color.r;
	p[3]=UINT8_MAX;
}

static int wallpaper_render(
	shell_prefs_wallpaper kind,uint32_t width,uint32_t height,uint32_t phase
){
	wallpaper_rgb top,bottom,glow_a,glow_b;
	size_t stride,bytes;
	uint32_t x,y;
	if(!width||!height)return -1;
	if(width>UINT16_MAX||height>UINT16_MAX)return -1;
	stride=(size_t)width*4U;
	if(stride>UINT16_MAX||stride>UINT32_MAX/height||stride>SIZE_MAX/height)return -1;
	bytes=stride*height;
	if(bytes>wallpaper_capacity){
		uint8_t *next=realloc(wallpaper_pixels,bytes);
		if(!next)return -1;
		wallpaper_pixels=next;
		wallpaper_capacity=bytes;
	}
	wallpaper_w=width;
	wallpaper_palette(kind,&top,&bottom,&glow_a,&glow_b);
	for(y=0;y<height;y++){
		uint32_t vt=height>1?(y<<8)/(height-1):0;
		wallpaper_rgb row=wallpaper_lerp(top,bottom,vt);
		for(x=0;x<width;x++){
			uint32_t ht=width>1?(x<<8)/(width-1):0;
			uint32_t radius=width>height?width/2U:height/2U;
			uint32_t first_x=width/5U,first_y=height/3U;
			uint32_t second_x=width*4U/5U,second_y=height*2U/3U;
			uint32_t first=wallpaper_blob(x,y,first_x,first_y,radius);
			uint32_t second=wallpaper_blob(x,y,second_x,second_y,radius);
			uint32_t motion=(x*3U+y*2U+phase*5U)&UINT8_MAX;
			wallpaper_rgb color=wallpaper_lerp(row,glow_b,
				kind==SHELL_PREFS_WALLPAPER_LIVE?((ht/12U+motion/4U)&UINT8_MAX):ht/12U
			);
			if(kind==SHELL_PREFS_WALLPAPER_LIVE){
				first_x=width/5U+(phase*width/3U)/UINT8_MAX;
				first_y=height/3U+(phase*height/5U)/UINT8_MAX;
				second_x=width*4U/5U-(phase*width/4U)/UINT8_MAX;
				second_y=height*2U/3U-(phase*height/6U)/UINT8_MAX;
				first=wallpaper_blob(x,y,first_x,first_y,radius);
				second=wallpaper_blob(x,y,second_x,second_y,radius);
			}
			color=wallpaper_lerp(color,glow_a,first/3U);
			color=wallpaper_lerp(color,glow_b,second/4U);
			wallpaper_put(x,y,color);
		}
	}
	wallpaper_dsc.header.magic=LV_IMAGE_HEADER_MAGIC;
	/* Opaque, so LVGL copies its rows instead of blending every pixel each time the screen behind redraws. */
	wallpaper_dsc.header.cf=LV_COLOR_FORMAT_XRGB8888;
	wallpaper_dsc.header.flags=0;
	wallpaper_dsc.header.w=(uint32_t)width;
	wallpaper_dsc.header.h=(uint32_t)height;
	wallpaper_dsc.header.stride=(uint16_t)stride;
	wallpaper_dsc.header.reserved_2=0;
	wallpaper_dsc.data_size=(uint32_t)bytes;
	wallpaper_dsc.data=wallpaper_pixels;
	return 0;
}

const lv_image_dsc_t *shell_wallpaper_image(
	shell_prefs_wallpaper wallpaper,shell_prefs_theme theme,
	uint32_t width,uint32_t height
){
	return shell_wallpaper_image_at(wallpaper,theme,width,height,0,false);
}

const lv_image_dsc_t *shell_wallpaper_image_at(
	shell_prefs_wallpaper wallpaper,shell_prefs_theme theme,
	uint32_t width,uint32_t height,uint64_t now_ms,bool power_save
){
	shell_prefs_wallpaper kind=wallpaper_resolve(wallpaper,theme);
	uint64_t frame=0;
	if(kind==SHELL_PREFS_WALLPAPER_SOLID)return NULL;
	if(kind==SHELL_PREFS_WALLPAPER_LIVE&&!power_save)
		frame=now_ms/SHELL_WALLPAPER_LIVE_FRAME_MS;
	if(wallpaper_cached_kind==(int)kind&&
		wallpaper_cached_w==width&&wallpaper_cached_h==height&&
		wallpaper_cached_frame==frame&&
		wallpaper_dsc.data)
		return &wallpaper_dsc;
	if(wallpaper_render(kind,width,height,(uint32_t)(frame&UINT8_MAX))<0)return NULL;
	wallpaper_cached_kind=(int)kind;
	wallpaper_cached_w=width;
	wallpaper_cached_h=height;
	wallpaper_cached_frame=frame;
	return &wallpaper_dsc;
}
