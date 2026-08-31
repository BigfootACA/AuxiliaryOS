/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_PRIVATE_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_PRIVATE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<gui/accessibility.h>
#include<gui/desktop-shell.h>
#include<gui/window-client.h>

#define DESKTOP_SHELL_ACCESSIBILITY_NODE_CAPACITY 64U
#define DESKTOP_SHELL_ACCESSIBILITY_ROOT_ID UINT64_C(1)
#define DESKTOP_SHELL_ACCESSIBILITY_WINDOW_ID UINT64_C(2)
#define DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_PANEL_ID UINT64_C(3)
#define DESKTOP_SHELL_ACCESSIBILITY_DESKTOPS_ID UINT64_C(4)
#define DESKTOP_SHELL_ACCESSIBILITY_LAUNCHER_ID UINT64_C(5)
#define DESKTOP_SHELL_ACCESSIBILITY_TASKS_ID UINT64_C(6)
#define DESKTOP_SHELL_ACCESSIBILITY_MOBILE_NAV_ID UINT64_C(7)
#define DESKTOP_SHELL_ACCESSIBILITY_CLOCK_ID UINT64_C(8)
#define DESKTOP_SHELL_ACCESSIBILITY_APPS_ID UINT64_C(9)
#define DESKTOP_SHELL_ACCESSIBILITY_QUERY_ID UINT64_C(10)
#define DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_APPS_ID UINT64_C(11)
#define DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_PREVIOUS_ID UINT64_C(12)
#define DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_NEXT_ID UINT64_C(13)
#define DESKTOP_SHELL_ACCESSIBILITY_LAUNCHER_PREVIOUS_ID UINT64_C(14)
#define DESKTOP_SHELL_ACCESSIBILITY_LAUNCHER_PAGE_ID UINT64_C(15)
#define DESKTOP_SHELL_ACCESSIBILITY_LAUNCHER_NEXT_ID UINT64_C(16)
#define DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_BASE UINT64_C(0x0010000000000000)
#define DESKTOP_SHELL_ACCESSIBILITY_APP_BASE UINT64_C(0x0020000000000000)
#define DESKTOP_SHELL_ACCESSIBILITY_TASK_BASE UINT64_C(0x0100000000000000)
#define DESKTOP_SHELL_ACCESSIBILITY_TASK_CLOSE_BASE UINT64_C(0x0200000000000000)
#define DESKTOP_SHELL_ACCESSIBILITY_NAV_BASE UINT64_C(0x0300000000000000)
#define DESKTOP_SHELL_ACCESSIBILITY_PREVIOUS_ID UINT64_C(0x030000000000000a)
#define DESKTOP_SHELL_ACCESSIBILITY_NEXT_ID UINT64_C(0x030000000000000b)

typedef struct desktop_shell_accessibility desktop_shell_accessibility;

struct desktop_shell_accessibility{
	gui_accessibility_node*nodes;
	gui_accessibility_tree tree;
	size_t capacity;
	char(*desktop_names)[32];
	size_t desktop_name_capacity;
	uint64_t focused_id;
	char summary[64];
	char launcher_page[32];
	bool dirty;
	bool published;
};

extern int desktop_shell_accessibility_init(
	desktop_shell_accessibility*accessibility
);
extern void desktop_shell_accessibility_destroy(
	desktop_shell_accessibility*accessibility
);
extern int desktop_shell_accessibility_build(
	desktop_shell_accessibility*accessibility,
	const gui_desktop_shell*shell
);
extern int desktop_shell_accessibility_publish(
	desktop_shell_accessibility*accessibility,
	const gui_desktop_shell*shell,gui_window_client*client
);
extern int desktop_shell_accessibility_handle_event(
	desktop_shell_accessibility*accessibility,
	gui_desktop_shell*shell,const struct window_event*event
);

#endif
