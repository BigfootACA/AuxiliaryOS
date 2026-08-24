/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_INPUT_H
#define AUXILIARYOS_GUI_INPUT_H

#include<stdint.h>
#include<stdbool.h>
#include<gui/geometry.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef enum gui_input_event_type gui_input_event_type;
typedef enum gui_input_modifier gui_input_modifier;
typedef struct gui_input_event gui_input_event;

enum gui_input_event_type{
	GUI_INPUT_POINTER_MOVE,
	GUI_INPUT_POINTER_DOWN,
	GUI_INPUT_POINTER_UP,
	GUI_INPUT_TOUCH_DOWN,
	GUI_INPUT_TOUCH_MOVE,
	GUI_INPUT_TOUCH_UP,
	GUI_INPUT_TOUCH_CANCEL,
	GUI_INPUT_KEY,
	GUI_INPUT_SCROLL,
};

enum gui_input_modifier{
	GUI_INPUT_MOD_SHIFT=1U<<0,
	GUI_INPUT_MOD_CTRL=1U<<1,
	GUI_INPUT_MOD_ALT=1U<<2,
	GUI_INPUT_MOD_META=1U<<3,
};

struct gui_input_event{
	unsigned type;
	gui_point position;
	uint32_t key;
	uint32_t touch_slot;
	uint32_t modifiers;
	int32_t delta_x;
	int32_t delta_y;
	bool primary;
	bool pressed;
};

#ifdef __cplusplus
}
#endif

#endif
