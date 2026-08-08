/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel window scene and presentation interfaces.
 */

#ifndef _KERNEL_VIDEO_WINDOW_H
#define _KERNEL_VIDEO_WINDOW_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>

typedef struct device device;
typedef struct window window;
typedef struct window_compositor window_compositor;
typedef struct window_config window_config;
typedef struct window_info window_info;

#define WINDOW_ID_AUTO UINT32_MAX

struct window_config{
	uint32_t id;
	int64_t x,y;
	size_t width,height;
	color_format format;
	uint8_t opacity;
	bool visible;
};

struct window_info{
	window_config config;
	int32_t z;
	size_t stride,buffer_size;
	uint64_t generation,frame;
};

extern int window_compositor_create(
	device*display,window_compositor**compositor
);
extern int window_compositor_destroy(window_compositor*compositor);
extern size_t window_compositor_count(window_compositor*compositor);
extern int window_compositor_commit(window_compositor*compositor);
extern int window_compositor_hit_test(
	window_compositor*compositor,int64_t x,int64_t y,window_info*info
);

extern int window_create(
	window_compositor*compositor,const window_config*config,window**result
);
extern int window_destroy(window*win);
extern screen*window_get_screen(window*win);
extern int window_get_info(window*win,window_info*info);
extern int window_move(window*win,int64_t x,int64_t y);
extern int window_resize(window*win,size_t width,size_t height);
extern int window_set_visible(window*win,bool visible);
extern int window_set_opacity(window*win,uint8_t opacity);
extern int window_raise(window*win);
extern int window_lower(window*win);
extern int window_damage(window*win,const area*dirty);
extern int window_present(window*win,const area*dirty);

#endif
