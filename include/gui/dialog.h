/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_DIALOG_H
#define AUXILIARYOS_GUI_DIALOG_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<gui/canvas.h>
#include<gui/font.h>
#include<gui/input.h>
#include<gui/theme.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GUI_DIALOG_NO_ACTION SIZE_MAX

typedef enum gui_dialog_button_flags gui_dialog_button_flags;
typedef enum gui_dialog_result gui_dialog_result;
typedef struct gui_dialog_button gui_dialog_button;
typedef struct gui_dialog gui_dialog;
typedef void(*gui_dialog_callback)(
	gui_dialog*dialog,gui_dialog_result result,size_t index,
	const gui_dialog_button*button,void*opaque
);

enum gui_dialog_button_flags{
	GUI_DIALOG_BUTTON_DISABLED=1U<<0,
	GUI_DIALOG_BUTTON_DEFAULT=1U<<1,
	GUI_DIALOG_BUTTON_CANCEL=1U<<2,
	GUI_DIALOG_BUTTON_DESTRUCTIVE=1U<<3,
};

enum gui_dialog_result{
	GUI_DIALOG_NONE,
	GUI_DIALOG_ACCEPTED,
	GUI_DIALOG_CANCELLED,
	GUI_DIALOG_DISMISSED,
};

struct gui_dialog_button{
	const char*label;
	size_t label_length;
	uint32_t flags;
	uintptr_t value;
};

struct gui_dialog{
	const char*title;
	size_t title_length;
	const char*message;
	size_t message_length;
	const gui_dialog_button*buttons;
	size_t button_count;
	gui_rect bounds;
	gui_rect frame;
	gui_rect title_frame;
	gui_rect message_frame;
	gui_rect buttons_frame;
	size_t focused;
	size_t hovered;
	size_t pressed;
	uint32_t button_gap;
	uint32_t button_height;
	uint32_t minimum_width;
	bool open;
	bool dismiss_on_outside;
	bool pointer_pressed;
	bool touch_active;
	uint32_t touch_slot;
	gui_dialog_callback callback;
	void*opaque;
};

extern int gui_dialog_init(
	gui_dialog*dialog,const char*title,size_t title_length,
	const char*message,size_t message_length,
	const gui_dialog_button*buttons,size_t button_count
);
extern int gui_dialog_set_content(
	gui_dialog*dialog,const char*title,size_t title_length,
	const char*message,size_t message_length
);
extern int gui_dialog_set_buttons(
	gui_dialog*dialog,const gui_dialog_button*buttons,size_t button_count
);
extern int gui_dialog_layout(
	gui_dialog*dialog,const gui_rect*bounds,
	const gui_font*font,const gui_theme*theme
);
extern int gui_dialog_open(
	gui_dialog*dialog,const gui_rect*bounds,
	const gui_font*font,const gui_theme*theme
);
extern int gui_dialog_close(gui_dialog*dialog);
extern int gui_dialog_dismiss(gui_dialog*dialog,gui_dialog_result result);
extern bool gui_dialog_is_open(const gui_dialog*dialog);
extern int gui_dialog_move_focus(gui_dialog*dialog,int direction);
extern int gui_dialog_activate(gui_dialog*dialog,size_t index);
extern int gui_dialog_button_frame(
	const gui_dialog*dialog,size_t index,gui_rect*frame
);
extern int gui_dialog_handle_event(
	gui_dialog*dialog,const gui_input_event*event
);
extern int gui_dialog_draw(
	gui_canvas*canvas,gui_dialog*dialog,const gui_font*font,const gui_theme*theme
);

#ifdef __cplusplus
}
#endif

#endif
