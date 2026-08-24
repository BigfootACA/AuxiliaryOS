/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_CONTROL_H
#define AUXILIARYOS_GUI_CONTROL_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<gui/canvas.h>
#include<gui/font.h>
#include<gui/theme.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef enum gui_control_type gui_control_type;
typedef enum gui_control_state gui_control_state;
typedef struct gui_control gui_control;
typedef struct gui_control_event gui_control_event;
typedef void(*gui_control_action)(gui_control*control,void*opaque);

enum gui_control_type{
	GUI_CONTROL_LABEL,
	GUI_CONTROL_BUTTON,
	GUI_CONTROL_CHECKBOX,
	GUI_CONTROL_SLIDER,
	GUI_CONTROL_PROGRESS,
};

enum gui_control_state{
	GUI_CONTROL_DISABLED=1U<<0,
	GUI_CONTROL_HOVER=1U<<1,
	GUI_CONTROL_PRESSED=1U<<2,
	GUI_CONTROL_FOCUSED=1U<<3,
	GUI_CONTROL_CHECKED=1U<<4,
};

enum gui_control_event_type{
	GUI_CONTROL_EVENT_POINTER_MOVE,
	GUI_CONTROL_EVENT_POINTER_DOWN,
	GUI_CONTROL_EVENT_POINTER_UP,
	GUI_CONTROL_EVENT_KEY,
};

struct gui_control_event{
	unsigned type;
	gui_point position;
	uint32_t key;
	bool primary;
};

struct gui_control{
	gui_control_type type;
	gui_rect frame;
	uint32_t state;
	uint8_t value;
	uint8_t minimum;
	uint8_t maximum;
	const char*text;
	const gui_font*font;
	gui_control_action action;
	void*opaque;
};

extern void gui_control_init(
	gui_control*control,gui_control_type type,const char*text
);
extern bool gui_control_hit_test(const gui_control*control,gui_point point);
extern int gui_control_handle_event(
	gui_control*control,const gui_control_event*event
);
extern int gui_control_draw(
	gui_canvas*canvas,const gui_control*control,const gui_theme*theme
);

#ifdef __cplusplus
}
#endif

#endif
