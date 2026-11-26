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
	GUI_WATCH_INPUT_MIXED,
}gui_watch_input;

typedef enum gui_watch_focus_action{
	GUI_WATCH_FOCUS_NONE,
	GUI_WATCH_FOCUS_PREVIOUS,
	GUI_WATCH_FOCUS_NEXT,
	GUI_WATCH_FOCUS_ACTIVATE,
	GUI_WATCH_FOCUS_BACK,
	GUI_WATCH_FOCUS_HOME,
	GUI_WATCH_FOCUS_TASKS,
}gui_watch_focus_action;

typedef enum gui_watch_power_state{
	GUI_WATCH_POWER_NORMAL,
	GUI_WATCH_POWER_AMBIENT,
	GUI_WATCH_POWER_LOW,
}gui_watch_power_state;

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
	uint32_t minimum_cell;
	uint32_t max_visible_apps;
	uint32_t max_task_stack;
	bool round_clip;
	bool touch_first;
	bool button_navigation;
}gui_watch_layout;

typedef struct gui_watch_power{
	gui_watch_power_state state;
	uint32_t refresh_hz;
	bool animations;
	bool gpu;
}gui_watch_power;

typedef struct gui_watch_policy{
	gui_rect output;
	gui_watch_layout layout;
	uint64_t generation;
	bool valid;
}gui_watch_policy;

typedef enum gui_watch_txn_step{
	GUI_WATCH_TXN_VALIDATE,
	GUI_WATCH_TXN_STAGE,
	GUI_WATCH_TXN_PUBLISH,
	GUI_WATCH_TXN_RESIZE,
	GUI_WATCH_TXN_PERSIST,
	GUI_WATCH_TXN_COMMITTED,
	GUI_WATCH_TXN_ROLLED_BACK,
}gui_watch_txn_step;

typedef struct gui_watch_transaction{
	gui_watch_policy before;
	gui_watch_policy candidate;
	gui_watch_txn_step step;
	bool committed;
}gui_watch_transaction;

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
extern int gui_watch_focus_action_for_axis(
	gui_watch_input input,uint16_t code,int32_t value,
	gui_watch_focus_action*action
);
extern int gui_watch_focus_action_for_gesture(
	gui_watch_input input,int32_t dx,int32_t dy,bool released,
	gui_watch_focus_action*action
);
extern bool gui_watch_rect_contains(const gui_rect*outer,const gui_rect*inner);
extern int gui_watch_grid_cells(
	const gui_watch_layout*layout,uint32_t workspace_width,
	uint32_t workspace_height,uint32_t padding,uint32_t gap,
	uint32_t*cell_width,uint32_t*cell_height
);
extern int gui_watch_policy_prepare(
	const gui_watch_display*display,const gui_rect*output,
	uint64_t generation,gui_watch_policy*policy
);
extern bool gui_watch_fullscreen_allowed(
	const gui_watch_policy*policy,bool system_surface
);
extern int gui_watch_transaction_prepare(
	const gui_watch_policy*before,const gui_watch_display*display,
	const gui_rect*output,uint64_t generation,gui_watch_transaction*transaction
);
extern int gui_watch_transaction_step(
	gui_watch_transaction*transaction,gui_watch_txn_step step,bool success
);
extern int gui_watch_power_transition(
	const gui_watch_power*before,gui_watch_power_state target,
	bool output_available,gui_watch_power*after
);

#endif
