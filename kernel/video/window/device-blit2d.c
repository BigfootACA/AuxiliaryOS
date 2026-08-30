/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Window character-device 2D acceleration ioctls.
 */

#define TAG "window-blit2d"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<sys/window.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/interaction/display/display.h>
#include<kernel/video/window.h>
#include"device-private.h"

static int window_uapi_blit2d_area(
	const struct window_ioctl_blit2d*request,const window_info*info,area*result
){
	if(unlikely(!request||!info||!result))RET(EINVAL);
	if(request->flags&~WINDOW_BLIT2D_FILL_FULL)RET(EINVAL);
	if(request->flags&WINDOW_BLIT2D_FILL_FULL){
		*result=(area){{0,0},{info->config.width,info->config.height}};
		return 0;
	}
	if(request->x>info->config.width||request->y>info->config.height||
		request->width>info->config.width-request->x||
		request->height>info->config.height-request->y)RET(EINVAL);
	if(!request->width||!request->height)RET(EINVAL);
	*result=(area){{request->x,request->y},{
		(uint64_t)request->x+request->width,
		(uint64_t)request->y+request->height
	}};
	return 0;
}

static void window_file_staging_screen(window_file*opened,screen*result){
	memzero(result,sizeof(*result));
	spinlock_init(&result->lock);
	result->buffer=opened->staging;
	result->width=opened->width;
	result->height=opened->height;
	result->stride=opened->stride;
	result->format=opened->format;
	result->buffer_size=opened->buffer_size;
}

static color window_uapi_blit2d_color(uint32_t argb){
	return color_gen_argb(
		(uint8_t)(argb>>24),(uint8_t)(argb>>16),
		(uint8_t)(argb>>8),(uint8_t)argb
	);
}

int window_file_blit2d_fill(
	window_file*opened,struct window_ioctl_blit2d*request
){
	window_info info;
	area dirty;
	screen staging;
	color fill;
	int r;
	if(unlikely(!opened||!request||request->version!=WINDOW_ABI_VERSION))RET(EINVAL);
	if(unlikely(!opened->win))RET(ENODEV);
	if(unlikely(!opened->staging))RET(ENODEV);
	if((r=window_get_info(opened->win,&info))!=0)return r;
	if((r=window_uapi_blit2d_area(request,&info,&dirty))!=0)return r;
	window_file_staging_screen(opened,&staging);
	fill=window_uapi_blit2d_color(request->argb);
	if((r=blit2d_fill(&staging,&dirty,fill))!=0)return r;
	return window_upload(
		opened->win,opened->staging,opened->buffer_size,opened->stride,&dirty
	);
}

int window_file_blit2d_status(
	window_file*opened,struct window_ioctl_blit2d_status*result
){
	blit2d_engine*engine;
	(void)opened;
	if(unlikely(!result))RET(EINVAL);
	memzero(result,sizeof(*result));
	result->version=WINDOW_ABI_VERSION;
	engine=blit2d_default_engine();
	if(!engine||!engine->name)return 0;
	result->flags|=WINDOW_BLIT2D_ENGINE_AVAILABLE;
	strncpy(result->engine,engine->name,sizeof(result->engine)-1);
	return 0;
}
