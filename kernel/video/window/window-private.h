/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_VIDEO_WINDOW_WINDOW_PRIVATE_H
#define KERNEL_VIDEO_WINDOW_WINDOW_PRIVATE_H

#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/atomic.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/workqueue.h>
#include<kernel/interaction/display/display.h>
#include<kernel/video/window.h>
#include<kernel/interaction/display/gfx2d.h>
#include<kernel/task/workqueue.h>
#include<kernel/task/task-api.h>

struct window_seat;

struct window{
	screen content;
	window_compositor*compositor;
	window_desktop*desktop;
	window*next;
	display_layer*layer;
	bool layer_state_pending;
	bool layer_state_old_visible;
	uint64_t layer_state_sequence;
	void*buffer;
	gfx_bo*bo;
	size_t buffer_size;
	size_t border_width;
	color border_color;
	uint64_t sequence;
	uint32_t id;
	bool registered;
	bool visible;
	/* Visible but not composited until the client presents into its newly mapped buffer. */
	bool content_pending;
	/* The manager was told that this window has a frame. */
	bool first_frame_told;
	bool input_ignore;
	bool keyboard_focus_ignore;
	uint32_t role;
	bool secure_input;
	bool system_cursor;
	bool cpu_exposed;
};

struct window_desktop{
	window_compositor*compositor;
	window_desktop*next;
	atomic_t references;
	size_t window_count;
	uint32_t id;
	uint64_t generation;
	bool registered;
};

struct window_compositor{
	spinlock lock;
	device*display;
	window*windows;
	window*modal;
	window_desktop*desktops;
	window_desktop*active_desktop;
	struct window_seat*seat;
	window_compositor*registry_next;
	size_t count;
	size_t desktop_count;
	uint64_t next_sequence;
	uint32_t next_id;
	uint32_t next_desktop_id;
	uint64_t next_layer_state_sequence;
	int64_t next_top_z;
	int64_t next_bottom_z;
	uint64_t generation;
	/* Damage held back by a deferred move, flushed by the paired one. */
	area deferred;
	bool deferred_valid;
	/* Damage a busy output refused, flushed by flush_work once the output has room. */
	area flush_area;
	bool flush_valid;
	workqueue*flush_wq;
	work_struct flush_work;
	bool registered;
	bool updating;
	bool committing;
	bool present_pending;
	delayed_work replay_work;
};

extern bool window_valid_locked(window*win,window_compositor*compositor);
extern bool window_desktop_valid_locked(window_desktop*desktop,window_compositor*compositor);
extern window_desktop*window_desktop_get_locked(
	window_desktop*desktop,window_compositor*compositor
);
extern int window_begin_update(window*win,window_compositor**result);
extern void window_end_update(window_compositor*compositor);
extern void window_end_scene_update(window_compositor*compositor);
extern bool window_apply_pending_layer_states(window_compositor*compositor);
extern int window_set_content_pending_flush(window *win, bool pending, bool flush);
extern void window_present_pending(window_compositor*compositor);
/* Whether a window has had its first frame since the last call. */
extern bool window_compositor_take_first_frames(window_compositor*compositor);
extern int window_layer_mapped_area(window*win,area*mapped);
/* The output's screen info at its logical size, which a rotation may swap. */
extern int window_output_logical_info(device*display,screen_info*info);
/* Test a point in logical output coordinates against the panel's safe area. */
extern bool window_output_pixel_allowed(device*display,int64_t x,int64_t y);
extern int window_refresh_transition(window*win,const area*old_area);
extern void window_discard_deferred(window_compositor*compositor);
extern int window_begin_commit(
	window_compositor*compositor,window*win,display_layer**layer
);
extern void window_end_commit(window_compositor*compositor);
extern int window_info_from_layer(window*win,const display_layer_info*layer,window_info*info);
extern int window_hit_test_locked(
	window_compositor*compositor,int64_t x,int64_t y,
	window**target,window_hit_info*info
);
typedef struct window_surface_prepared {
	void *buffer;
	gfx_bo *bo;
	size_t width;
	size_t height;
	size_t stride;
	size_t size;
	size_t allocation_size;
	size_t content_offset;
	size_t bytes;
	size_t border_width;
	color_format format;
	color border_color;
} window_surface_prepared;

extern int window_surface_alloc_prepared(
	const window_config *config, window_surface_prepared *prepared
);
extern void window_surface_release_prepared(window_surface_prepared *prepared);
extern int window_surface_attach(
	window *win, const window_config *config,
	const display_layer_state *state, window_surface_prepared *prepared
);
extern int window_surface_create(window*win,const window_config*config,const display_layer_state*state);
extern screen*window_surface_screen(window*win);
extern int window_surface_destroy_detach(window *win, void **old_buffer, gfx_bo **old_bo);
extern void window_surface_free_detached(void *buffer, gfx_bo *bo);
extern int window_surface_destroy(window*win);
extern int window_create_on_desktop_retry(
	window_desktop *desktop, const window_config *config,
	window **result, unsigned int retry_limit
);
extern bool window_surface_has_transparent_corners(size_t border,color_format format);
extern size_t window_surface_corner_radius(
	size_t width,size_t height,size_t border,color_format format
);
extern int window_surface_upload(
	struct window *win, const void *buffer, size_t buffer_size,
	size_t stride, const area *dirty, gfx_bo *bo, bool swap,
	void **old_buffer_out, gfx_bo **old_bo_out
);
extern int window_surface_snapshot(
	window*win,void*buffer,size_t buffer_size,size_t width,size_t height,
	size_t stride,color_format format,uint64_t*frame
);
extern int window_surfaces_prepare(window_compositor*compositor,window***windows,size_t*count);
extern void window_surfaces_finish(window**windows,size_t count,bool committed);

#endif
