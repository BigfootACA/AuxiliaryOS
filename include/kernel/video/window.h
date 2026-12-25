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
struct gfx_bo;
typedef struct window window;
typedef struct window_compositor window_compositor;
typedef struct window_desktop window_desktop;
typedef struct window_config window_config;
typedef struct window_info window_info;
typedef struct window_desktop_info window_desktop_info;
typedef struct window_hit_info window_hit_info;

#define WINDOW_ID_AUTO UINT32_MAX
#define WINDOW_DESKTOP_ID_DEFAULT 0
#define WINDOW_DESKTOP_ID_AUTO UINT32_MAX

struct window_config{
	uint32_t id;
	int64_t x;
	int64_t y;
	size_t width;
	size_t height;
	size_t border_width;
	color_format format;
	color border_color;
	uint8_t opacity;
	bool visible;
	bool input_ignore;
	bool keyboard_focus_ignore;
	uint32_t role;
	/* Synthetic input is not delivered to this window. */
	bool secure_input;
};

struct window_info{
	window_config config;
	int32_t z;
	size_t stride;
	size_t buffer_size;
	size_t frame_width;
	size_t frame_height;
	uint64_t generation;
	uint64_t frame;
};

#define WINDOW_HIT_CLIENT        BIT(0)
#define WINDOW_HIT_BORDER_LEFT   BIT(1)
#define WINDOW_HIT_BORDER_RIGHT  BIT(2)
#define WINDOW_HIT_BORDER_TOP    BIT(3)
#define WINDOW_HIT_BORDER_BOTTOM BIT(4)

struct window_hit_info{
	window_info window;
	/* Coordinates are relative to the client origin. */
	int64_t local_x;
	int64_t local_y;
	uint32_t region;
};

struct window_desktop_info{
	uint32_t id;
	size_t window_count;
	uint64_t generation;
	bool active;
};

extern int window_compositor_create(
	device*display,window_compositor**compositor
);
extern int window_compositor_destroy(window_compositor*compositor);
extern size_t window_compositor_count(window_compositor*compositor);
extern size_t window_compositor_desktop_count(window_compositor*compositor);
/* Returned desktop references must be released with window_desktop_put(). */
extern int window_compositor_active_desktop(
	window_compositor*compositor,window_desktop**desktop
);
extern int window_compositor_find_desktop(
	window_compositor*compositor,uint32_t id,window_desktop**desktop
);
extern int window_compositor_find_desktop_index(
	window_compositor*compositor,uint32_t index,window_desktop**desktop
);
extern int window_compositor_commit(window_compositor*compositor);
/* Commit the active scene with damage covering the complete output. */
extern int window_compositor_commit_full(window_compositor*compositor);
extern int window_compositor_hit_test(
	window_compositor*compositor,int64_t x,int64_t y,window_info*info
);
extern int window_compositor_hit_test_detailed(
	window_compositor*compositor,int64_t x,int64_t y,window_hit_info*info
);

extern int window_create(
	window_compositor*compositor,const window_config*config,window**result
);
extern int window_create_on_desktop(
	window_desktop*desktop,const window_config*config,window**result
);
extern int window_destroy(window*win);
/* Returned desktop references must be released with window_desktop_put(). */
extern window_desktop*window_get_desktop(window*win);
extern screen*window_get_screen(window*win);
extern int window_get_info(window*win,window_info*info);
extern int window_move(window*win,int64_t x,int64_t y);
/* Move without flushing; the next non-deferred move composes both rectangles. */
extern int window_move_deferred(window*win,int64_t x,int64_t y,bool defer);
/* Atomically update position and opacity in one layer state transaction. */
extern int window_move_opacity(window*win,int64_t x,int64_t y,uint8_t opacity,bool defer);
/* Atomically update position, scaled destination size (0 resets 1:1), opacity, and corner radius. */
extern int window_transform(
	window*win,int64_t x,int64_t y,uint32_t width,uint32_t height,
	uint8_t opacity,uint32_t corner_radius,bool defer
);
extern int window_resize(window*win,size_t width,size_t height);
extern int window_set_border(window*win,size_t width,color border_color);
extern int window_set_visible(window*win,bool visible);
/* Holds a visible window out of composition until its client presents; input is unaffected. */
extern int window_set_content_pending(window*win,bool pending);
extern int window_set_secure_input(window*win,bool secure);
extern int window_set_modal(window*win,bool modal);
extern int window_set_cursor(window*win,bool cursor);
extern int window_set_opacity_deferred(window *win, uint8_t opacity, bool defer);
/* As display_layer_set_solid(); ENOTSUP for a window with a border of its own colour, or one the kernel draws in. */
extern int window_set_solid(window *win, uint64_t generation, const uint32_t *argb);
extern int window_set_opacity(window*win,uint8_t opacity);
extern int window_raise(window*win);
extern int window_lower(window*win);
extern bool window_ignores_input(const window*win);
extern int window_damage(window*win,const area*dirty);
extern int window_present(window*win,const area*dirty);
extern int window_upload(
	window*win,const void*buffer,size_t buffer_size,
	size_t stride,const area*dirty
);
extern int window_upload_bo(window*win,struct gfx_bo*bo,const area*dirty);
extern int window_upload_bo_swap(window*win,struct gfx_bo*bo,const area*dirty);

/* A successfully created desktop also returns one caller-owned reference. */
extern int window_desktop_create(
	window_compositor*compositor,uint32_t id,window_desktop**desktop
);
extern void window_desktop_put(window_desktop*desktop);
/* Successful destruction consumes the caller-owned desktop reference. */
extern int window_desktop_destroy(window_desktop*desktop);
extern int window_desktop_get_info(
	window_desktop*desktop,window_desktop_info*info
);
extern int window_desktop_activate(window_desktop*desktop);
extern int window_set_desktop(window*win,window_desktop*desktop);

#endif
