/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_CALCULATOR_PRIVATE_H
#define AUXILIARYOS_USER_CALCULATOR_PRIVATE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<gui/canvas.h>
#include<gui/control.h>
#include<gui/font.h>
#include<gui/theme.h>
#include<gui/window-client.h>
#include<sys/window.h>

#define CALCULATOR_DISPLAY_CAPACITY 64U
#define CALCULATOR_BUTTON_COLUMNS 4U
#define CALCULATOR_BUTTON_ROWS 5U
#define CALCULATOR_BUTTON_COUNT (CALCULATOR_BUTTON_COLUMNS*CALCULATOR_BUTTON_ROWS)
#define CALCULATOR_BUTTON_NONE UINT32_MAX
#define CALCULATOR_ACCESSIBILITY_ROOT_ID UINT64_C(1)
#define CALCULATOR_ACCESSIBILITY_WINDOW_ID UINT64_C(2)
#define CALCULATOR_ACCESSIBILITY_READOUT_ID UINT64_C(3)
#define CALCULATOR_ACCESSIBILITY_DISPLAY_ID UINT64_C(4)
#define CALCULATOR_ACCESSIBILITY_BUTTON_BASE UINT64_C(100)
#define CALCULATOR_ACCESSIBILITY_NODE_COUNT (4U+CALCULATOR_BUTTON_COUNT)

typedef enum calculator_action calculator_action;
typedef enum calculator_error calculator_error;
typedef struct calculator_button_definition calculator_button_definition;
typedef struct calculator_model calculator_model;
typedef struct calculator_layout calculator_layout;
typedef struct calculator_keyboard calculator_keyboard;
typedef struct calculator_config calculator_config;
typedef struct calculator_app calculator_app;

enum calculator_action{
	CALCULATOR_ACTION_DIGIT_0,
	CALCULATOR_ACTION_DIGIT_1,
	CALCULATOR_ACTION_DIGIT_2,
	CALCULATOR_ACTION_DIGIT_3,
	CALCULATOR_ACTION_DIGIT_4,
	CALCULATOR_ACTION_DIGIT_5,
	CALCULATOR_ACTION_DIGIT_6,
	CALCULATOR_ACTION_DIGIT_7,
	CALCULATOR_ACTION_DIGIT_8,
	CALCULATOR_ACTION_DIGIT_9,
	CALCULATOR_ACTION_DECIMAL,
	CALCULATOR_ACTION_ADD,
	CALCULATOR_ACTION_SUBTRACT,
	CALCULATOR_ACTION_MULTIPLY,
	CALCULATOR_ACTION_DIVIDE,
	CALCULATOR_ACTION_LEFT_PAREN,
	CALCULATOR_ACTION_RIGHT_PAREN,
	CALCULATOR_ACTION_EQUALS,
	CALCULATOR_ACTION_CLEAR,
	CALCULATOR_ACTION_BACKSPACE,
	CALCULATOR_ACTION_SIGN_TOGGLE,
	CALCULATOR_ACTION_PERCENT,
};

enum calculator_error{
	CALCULATOR_ERROR_NONE,
	CALCULATOR_ERROR_SYNTAX,
	CALCULATOR_ERROR_DIVIDE_BY_ZERO,
	CALCULATOR_ERROR_RANGE,
};

enum calculator_key_result{
	CALCULATOR_KEY_NONE,
	CALCULATOR_KEY_ACTION,
	CALCULATOR_KEY_QUIT,
};

struct calculator_button_definition{
	const char*label;
	const char*accessible_name;
	calculator_action action;
};

struct calculator_model{
	char*expression;
	size_t expression_length;
	size_t expression_capacity;
	char*history;
	size_t history_length;
	size_t history_capacity;
	char display[CALCULATOR_DISPLAY_CAPACITY];
	calculator_error error;
	bool evaluated;
	bool dirty;
};

struct calculator_layout{
	gui_rect title;
	gui_rect readout;
	gui_rect history;
	gui_rect display;
	gui_rect buttons[CALCULATOR_BUTTON_COUNT];
	bool compact;
};

struct calculator_keyboard{
	bool shift_left;
	bool shift_right;
};

struct calculator_config{
	const gui_window_client_ops*window_ops;
	void*window_opaque;
	unsigned output;
};

struct calculator_app{
	calculator_model model;
	calculator_layout layout;
	gui_window_client window;
	gui_canvas canvas;
	gui_control controls[CALCULATOR_BUTTON_COUNT];
	gui_accessibility_node accessibility_nodes[CALCULATOR_ACCESSIBILITY_NODE_COUNT];
	gui_accessibility_tree accessibility_tree;
	gui_theme theme;
	uint64_t cookie;
	uint32_t hover_button;
	uint32_t pressed_button;
	uint32_t accessibility_focused_button;
	uint32_t touch_slot;
	unsigned output;
	bool initialized;
	bool running;
	bool window_alive;
	bool focused;
	bool touch_pressed;
	calculator_keyboard keyboard;
};

extern const calculator_button_definition calculator_buttons[CALCULATOR_BUTTON_COUNT];

extern void calculator_model_init(calculator_model*model);
extern void calculator_model_destroy(calculator_model*model);
extern const char*calculator_model_expression(const calculator_model*model);
extern const char*calculator_model_history(const calculator_model*model);
extern int calculator_model_apply(calculator_model*model,calculator_action action);
extern const char*calculator_error_text(calculator_error error);
extern void calculator_keyboard_reset(calculator_keyboard*keyboard);
extern int calculator_keyboard_translate(
	calculator_keyboard*keyboard,uint16_t code,int32_t value,
	calculator_action*action
);

extern int calculator_layout_compute(calculator_layout*layout,uint32_t width,uint32_t height,const gui_theme*theme);
extern uint32_t calculator_layout_hit(const calculator_layout*layout,gui_point point);

extern int calculator_render(calculator_app*app);
extern int calculator_accessibility_build(calculator_app*app);
extern int calculator_accessibility_publish(calculator_app*app);
extern int calculator_accessibility_handle_event(
	calculator_app*app,const struct window_event*event
);
extern int calculator_handle_event(calculator_app*app,const struct window_event*event);
extern int calculator_app_reconfigure(calculator_app*app);

extern int calculator_app_init(calculator_app*app,const calculator_config*config);
extern int calculator_app_open(calculator_app*app);
extern int calculator_app_step(calculator_app*app,int timeout_ms);
extern int calculator_app_destroy(calculator_app*app);

#endif
