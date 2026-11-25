/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_TASKBAR_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_TASKBAR_H

#include"launcher-apps.h"
#include<gui/wm-protocol.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

typedef struct desktop_shell_taskbar_item desktop_shell_taskbar_item;
typedef struct desktop_shell_taskbar desktop_shell_taskbar;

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

#endif
