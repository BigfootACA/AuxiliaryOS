/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_SYSTEM_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_SYSTEM_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include"desktop-shell-private.h"
#include<gui/desktop-shell.h>
#include<gui/window-client.h>

#define DESKTOP_SHELL_MAX_DISPLAYS WINDOW_DEVICE_MAX
#define DESKTOP_SHELL_MAX_INPUTS 32U

typedef struct desktop_shell_display desktop_shell_display;
typedef struct desktop_shell_input_device desktop_shell_input_device;

typedef enum desktop_shell_drag_kind{
	DESKTOP_SHELL_DRAG_NONE,
	DESKTOP_SHELL_DRAG_MOVE,
	DESKTOP_SHELL_DRAG_RESIZE,
}desktop_shell_drag_kind;

typedef struct desktop_shell_drag{
	desktop_shell_drag_kind kind;
	uint32_t window_id;
	uint32_t region;
	uint32_t slot;
	int64_t pointer_x;
	int64_t pointer_y;
	int64_t x;
	int64_t y;
	uint32_t width;
	uint32_t height;
}desktop_shell_drag;

struct desktop_shell_display{
	gui_window_client client;
	gui_desktop_shell shell;
	desktop_shell_accessibility accessibility;
	gui_desktop_shell_input input;
	gui_canvas canvas;
	desktop_shell_drag drag;
	uint64_t manager_generation;
	uint64_t cookie;
	uint32_t window_id;
	unsigned output;
	bool manager;
	bool active;
};

struct desktop_shell_input_device{
	gui_desktop_shell_input state;
	uint8_t partial[sizeof(struct input_event)];
	size_t partial_size;
	size_t display_index;
	int fd;
	bool active;
};

extern int desktop_shell_display_open(
	desktop_shell_display*display,unsigned output,
	gui_desktop_shell_mode mode,gui_desktop_shell_theme theme
);
extern void desktop_shell_display_close(desktop_shell_display*display);
extern int desktop_shell_display_events(desktop_shell_display*display);
extern int desktop_shell_display_flush(desktop_shell_display*display);
extern int desktop_shell_display_sync_windows(desktop_shell_display*display);

extern int desktop_shell_input_open(
	desktop_shell_input_device*input,const char*path,
	uint32_t width,uint32_t height
);
extern void desktop_shell_input_close(desktop_shell_input_device*input);
extern int desktop_shell_input_events(
	desktop_shell_input_device*input,gui_desktop_shell*shell
);

extern void desktop_shell_reap(
	desktop_shell_display*displays,size_t display_count
);

#endif
