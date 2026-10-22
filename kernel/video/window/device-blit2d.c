/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * 2D acceleration for a client's window:
 *
 *   Blit2dFill {argb, x?, y?, width?, height?}: the rectangle, or the whole
 *                              window without one, filled and shown
 *   Blit2dStatus               {available, engine}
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

static int window_blit2d_area(window_request*request,const window_info*info,area*result){
	uint32_t x,y,width,height;
	int r;
	if((r=window_arg_u32(request,"width",&width))==ENOENT){
		*result=(area){{0,0},{info->config.width,info->config.height}};
		return 0;
	}
	if(r||(r=window_arg_require(window_arg_u32(request,"height",&height)))||
		(r=window_arg_require(window_arg_u32(request,"x",&x)))||
		(r=window_arg_require(window_arg_u32(request,"y",&y))))return r;
	if(x>info->config.width||y>info->config.height||
		width>info->config.width-x||height>info->config.height-y||!width||!height)RET(EINVAL);
	*result=(area){{x,y},{(uint64_t)x+width,(uint64_t)y+height}};
	return 0;
}

static void window_client_staging_screen(window_client*client,screen*result){
	memzero(result,sizeof(*result));
	spinlock_init(&result->lock);
	result->buffer=client->staging.buffer;
	result->width=client->staging.width;
	result->height=client->staging.height;
	result->stride=client->staging.stride;
	result->format=client->staging.format;
	result->buffer_size=client->staging.buffer_size;
}

int window_method_blit2d_fill(window_request*request){
	window_client*client=request->client;
	window_info info;
	area dirty;
	screen staging;
	uint32_t argb;
	int r;
	if((r=window_arg_require(window_arg_u32(request,"argb",&argb))))return r;
	if(unlikely(!client->win||!client->staging.buffer))RET(ENODEV);
	if((r=window_get_info(client->win,&info))!=0)return r;
	if((r=window_blit2d_area(request,&info,&dirty))!=0)return r;
	window_client_staging_screen(client,&staging);
	if((r=blit2d_fill(&staging,&dirty,window_color_from_argb(argb)))!=0)return r;
	return window_upload(
		client->win,client->staging.buffer,client->staging.buffer_size,client->staging.stride,&dirty
	);
}

int window_method_blit2d_status(window_request*request){
	blit2d_engine*engine=blit2d_default_engine();
	bool available=engine&&engine->name;
	window_reply_bool(request,"available",available);
	window_reply_string(request,"engine",available?engine->name:"");
	return 0;
}
