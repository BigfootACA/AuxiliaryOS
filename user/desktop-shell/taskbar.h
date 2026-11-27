/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_TASKBAR_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_TASKBAR_H

#include"launcher-apps.h"
#include<gui/wm-protocol.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/types.h>

typedef struct desktop_shell_taskbar_item desktop_shell_taskbar_item;
typedef struct desktop_shell_taskbar desktop_shell_taskbar;
typedef struct desktop_shell_taskbar_launches desktop_shell_taskbar_launches;

enum desktop_shell_taskbar_action{
	DESKTOP_SHELL_TASKBAR_LAUNCH,
	DESKTOP_SHELL_TASKBAR_ACTIVATE,
	DESKTOP_SHELL_TASKBAR_MINIMIZE,
};

struct desktop_shell_taskbar_item{
	/* SIZE_MAX means this is an unpinned running window. */
	size_t app_index;
	/* SIZE_MAX means the pinned application is not currently represented. */
	size_t window_index;
};

struct desktop_shell_taskbar{
	desktop_shell_taskbar_item*items;
	size_t count;
	size_t capacity;
};

#define DESKTOP_SHELL_TASKBAR_PENDING_MAX 32U

struct desktop_shell_taskbar_pending_launch{
	const char*program;
	pid_t pid;
	uint64_t deadline_ms;
};

struct desktop_shell_taskbar_launches{
	struct desktop_shell_taskbar_pending_launch entries[
		DESKTOP_SHELL_TASKBAR_PENDING_MAX
	];
	size_t count;
};

typedef int (*desktop_shell_taskbar_minimize_fn)(uint32_t id,void*opaque);

extern int desktop_shell_taskbar_build(
	desktop_shell_taskbar*bar,const desktop_shell_launcher_apps*apps,
	size_t pinned_count,const struct wm_window_info*windows,size_t window_count,
	uint32_t desktop
);
extern void desktop_shell_taskbar_clear(desktop_shell_taskbar*bar);
extern size_t desktop_shell_taskbar_item_active_index(
	const desktop_shell_taskbar*bar,const struct wm_window_info*windows,
	size_t window_count,uint32_t previous_id
);
extern enum desktop_shell_taskbar_action desktop_shell_taskbar_action_for(
	const desktop_shell_taskbar_item*item,const struct wm_window_info*windows,
	size_t window_count,uint32_t active_id
);
/* Decide a click using the focus before pointer-down and the current WM focus. */
extern enum desktop_shell_taskbar_action desktop_shell_taskbar_action_for_focus(
	const desktop_shell_taskbar_item*item,const struct wm_window_info*windows,
	size_t window_count,uint32_t previous_focus_id,uint32_t current_focus_id
);
extern bool desktop_shell_taskbar_find_window_index(
	const struct wm_window_info*windows,size_t window_count,uint32_t id,
	uint32_t desktop,size_t*index
);
extern int desktop_shell_taskbar_minimize_if_pressed(
	const desktop_shell_taskbar_item*item,const struct wm_window_info*windows,
	size_t window_count,uint32_t previous_focus_id,uint32_t current_focus_id,
	desktop_shell_taskbar_minimize_fn minimize,void*opaque,bool*did_minimize
);
/* Test-only fault injection for the allocation failure path. */
extern void desktop_shell_taskbar_test_set_allocation_failure(bool enabled);
extern bool desktop_shell_taskbar_launch_pending(
	desktop_shell_taskbar_launches*launches,const char*program,uint64_t now_ms
);
extern void desktop_shell_taskbar_launch_add(
	desktop_shell_taskbar_launches*launches,const char*program,pid_t pid,
	uint64_t deadline_ms
);
extern void desktop_shell_taskbar_launch_reap(
	desktop_shell_taskbar_launches*launches,pid_t pid
);
extern void desktop_shell_taskbar_launch_reconcile(
	desktop_shell_taskbar_launches*launches,
	const struct wm_window_info*windows,size_t count,uint64_t now_ms
);

#endif
