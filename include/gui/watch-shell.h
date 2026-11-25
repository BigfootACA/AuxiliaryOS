/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_WATCH_SHELL_H
#define AUXILIARYOS_GUI_WATCH_SHELL_H

#include<gui/geometry.h>
#include<stdbool.h>
#include<stdint.h>

/* A watch surface is deliberately small and has one of these clip shapes. */
typedef enum gui_watch_shape{
	GUI_WATCH_SHAPE_SQUARE,
	GUI_WATCH_SHAPE_ROUND,
}gui_watch_shape;

typedef enum gui_watch_input{
	GUI_WATCH_INPUT_TOUCH,
	GUI_WATCH_INPUT_BUTTONS,
}gui_watch_input;

typedef enum gui_watch_focus_action{
	GUI_WATCH_FOCUS_NONE,
	GUI_WATCH_FOCUS_PREVIOUS,
	GUI_WATCH_FOCUS_NEXT,
	GUI_WATCH_FOCUS_ACTIVATE,
	GUI_WATCH_FOCUS_BACK,
}gui_watch_focus_action;

typedef struct gui_watch_display{
	uint32_t width;
	uint32_t height;
	uint32_t dpi;
	gui_watch_shape shape;
	gui_watch_input input;
}gui_watch_display;

typedef struct gui_watch_layout{
	gui_rect content;
	uint32_t dpi;
	uint32_t minimum_target;
	uint32_t max_visible_apps;
	uint32_t max_task_stack;
	bool round_clip;
	bool touch_first;
	bool button_navigation;
}gui_watch_layout;

/* Returns true for a display small enough to use the Watch shell policy. */
extern bool gui_watch_display_is_small(const gui_watch_display*display);
/* Builds the safe content rectangle and input policy for a Watch display. */
extern int gui_watch_layout_make(
	const gui_watch_display*display,const gui_rect*output,
	gui_watch_layout*layout
);
extern const char*gui_watch_shape_name(gui_watch_shape shape);
extern const char*gui_watch_input_name(gui_watch_input input);
/* Translate a button press into the focus action consumed by the shell. */
extern int gui_watch_focus_action_for_key(
	gui_watch_input input,uint16_t code,int32_t value,
	gui_watch_focus_action*action
);

#endif
