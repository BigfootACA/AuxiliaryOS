/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_SCROLL_H
#define AUXILIARYOS_GUI_SCROLL_H

#include<stdint.h>
#include<gui/canvas.h>
#include<gui/input.h>
#include<gui/theme.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GUI_SCROLL_WHEEL_HI_RES_UNITS 120

typedef enum gui_scroll_axis gui_scroll_axis;
typedef struct gui_scroll_rect gui_scroll_rect;
typedef struct gui_scroll_view gui_scroll_view;
typedef struct gui_scroll_axis_input gui_scroll_axis_input;
typedef struct gui_scrollbar_state gui_scrollbar_state;
typedef int(*gui_scroll_draw_fn)(
	gui_canvas*canvas,const gui_rect*viewport,
	uint64_t offset_x,uint64_t offset_y,void*opaque
);

enum gui_scroll_axis{
	GUI_SCROLL_HORIZONTAL,
	GUI_SCROLL_VERTICAL,
};

struct gui_scroll_rect{
	uint64_t x;
	uint64_t y;
	uint64_t width;
	uint64_t height;
};

struct gui_scroll_view{
	uint64_t content_width;
	uint64_t content_height;
	uint64_t viewport_width;
	uint64_t viewport_height;
	uint64_t offset_x;
	uint64_t offset_y;
};

struct gui_scroll_axis_input{
	int64_t vertical_remainder;
	int64_t horizontal_remainder;
};

struct gui_scrollbar_state{
	bool hovered;
	bool dragging;
	bool touch_active;
	int32_t grab_offset;
	uint32_t minimum_thumb;
	uint32_t thumb_length;
	uint32_t touch_slot;
};

extern void gui_scroll_init(gui_scroll_view*view);
extern int gui_scroll_set_extents(
	gui_scroll_view*view,uint64_t content_width,uint64_t content_height,
	uint64_t viewport_width,uint64_t viewport_height
);
extern int gui_scroll_to(gui_scroll_view*view,uint64_t x,uint64_t y);
extern int gui_scroll_by(gui_scroll_view*view,int64_t x,int64_t y);
extern int gui_scroll_reveal(gui_scroll_view*view,const gui_scroll_rect*rect);
extern uint64_t gui_scroll_max_offset(const gui_scroll_view*view,gui_scroll_axis axis);
extern void gui_scroll_axis_input_reset(gui_scroll_axis_input*input);
extern int gui_scroll_axis_input_steps(
	gui_scroll_axis_input*input,uint16_t code,int32_t value
);
extern int gui_scrollbar_thumb(
	const gui_scroll_view*view,gui_scroll_axis axis,
	const gui_rect*track,uint32_t minimum,gui_rect*thumb
);
extern int gui_scrollbar_drag(
	gui_scroll_view*view,gui_scroll_axis axis,const gui_rect*track,
	uint32_t thumb_length,int32_t pointer,int32_t grab_offset
);
extern void gui_scrollbar_state_init(gui_scrollbar_state*state);
extern int gui_scrollbar_handle_event(
	gui_scroll_view*view,gui_scrollbar_state*state,gui_scroll_axis axis,
	const gui_rect*track,const gui_input_event*event
);
extern int gui_scrollbar_draw(
	gui_canvas*canvas,const gui_scroll_view*view,gui_scroll_axis axis,
	const gui_rect*track,const gui_theme*theme,const gui_scrollbar_state*state
);
extern int gui_scroll_view_draw(
	gui_canvas*canvas,const gui_scroll_view*view,const gui_rect*viewport,
	gui_scroll_draw_fn draw,void*opaque
);

#ifdef __cplusplus
}
#endif

#endif
