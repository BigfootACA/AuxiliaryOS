/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_TASK_PREVIEW_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_TASK_PREVIEW_H

#include<gui/wm-protocol.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

typedef struct desktop_shell_task_preview desktop_shell_task_preview;
typedef struct desktop_shell_task_preview_cache desktop_shell_task_preview_cache;

typedef int (*desktop_shell_task_preview_fetch)(
	void*opaque,uint32_t id,uint64_t birth,uint32_t width,uint32_t height,
	void*pixels,size_t capacity,struct wm_snapshot_info*result
);
typedef void (*desktop_shell_task_preview_release)(
	void*opaque,const void*pixels
);

struct desktop_shell_task_preview{
	desktop_shell_task_preview*next;
	uint8_t*pixels;
	size_t size;
	uint32_t id;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint64_t frame;
	uint64_t birth,revision;
	bool seen;
};

struct desktop_shell_task_preview_cache{
	desktop_shell_task_preview*entries;
	size_t count;
	desktop_shell_task_preview_release release;
	void*release_opaque;
	/* The failure told last, so one that stays is not told at every redraw. */
	int failure;
};

/* Whether a window left without a preview by this error is news to tell. */
extern bool desktop_shell_task_preview_failed(
	desktop_shell_task_preview_cache*cache,int error
);
extern void desktop_shell_task_preview_cache_init(
	desktop_shell_task_preview_cache*cache
);
extern void desktop_shell_task_preview_cache_set_release(
	desktop_shell_task_preview_cache*cache,
	desktop_shell_task_preview_release release,void*opaque
);
extern void desktop_shell_task_preview_cache_destroy(
	desktop_shell_task_preview_cache*cache
);
extern void desktop_shell_task_preview_cache_begin(
	desktop_shell_task_preview_cache*cache
);
extern void desktop_shell_task_preview_cache_finish(
	desktop_shell_task_preview_cache*cache
);
extern int desktop_shell_task_preview_size(
	uint32_t source_width,uint32_t source_height,
	uint32_t maximum_width,uint32_t maximum_height,
	uint32_t*width,uint32_t*height
);
extern size_t desktop_shell_task_active_index(
	const struct wm_window_info*windows,size_t count,uint32_t previous_id
);
extern size_t desktop_shell_taskbar_active_index(
	const struct wm_window_info*windows,size_t count,uint32_t previous_id
);
extern desktop_shell_task_preview*desktop_shell_task_preview_cache_get(
	desktop_shell_task_preview_cache*cache,const struct wm_window_info*window,
	uint32_t maximum_width,uint32_t maximum_height,
	desktop_shell_task_preview_fetch fetch,void*opaque
);

#endif
