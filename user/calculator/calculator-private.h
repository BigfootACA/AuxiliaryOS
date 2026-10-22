/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_CALCULATOR_PRIVATE_H
#define AUXILIARYOS_USER_CALCULATOR_PRIVATE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<lvgl.h>
#include<sys/window.h>

#define CALCULATOR_DISPLAY_CAPACITY 64U
#define CALCULATOR_BUTTON_COLUMNS 4U
#define CALCULATOR_BUTTON_ROWS 5U
#define CALCULATOR_BUTTON_COUNT (CALCULATOR_BUTTON_COLUMNS*CALCULATOR_BUTTON_ROWS)

typedef enum calculator_action calculator_action;
typedef enum calculator_error calculator_error;
typedef struct calculator_button_definition calculator_button_definition;
typedef struct calculator_model calculator_model;
typedef struct calculator_keyboard calculator_keyboard;
typedef struct calculator_ui calculator_ui;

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

struct calculator_keyboard{
	bool shift_left;
	bool shift_right;
};

/* The window: the model, and the readout that shows it. */
struct calculator_ui{
	calculator_model model;
	calculator_keyboard keyboard;
	lv_obj_t*history;
	lv_obj_t*result;
	bool sync_pending;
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

extern void calculator_ui_init(calculator_ui*ui);
extern void calculator_ui_destroy(calculator_ui*ui);
/* An aux_lv_app_build_fn and aux_lv_app_event_fn, opaque the calculator_ui. */
extern void calculator_ui_build(lv_obj_t*screen,void*opaque);
extern int calculator_ui_event(const struct window_event*event,void*opaque);
/* Shows the model in the readout now, rather than once LVGL runs its timers. */
extern void calculator_ui_sync(calculator_ui*ui);

#endif
