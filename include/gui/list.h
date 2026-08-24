/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_LIST_H
#define AUXILIARYOS_GUI_LIST_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<gui/font.h>
#include<gui/input.h>
#include<gui/scroll.h>
#include<gui/theme.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GUI_LIST_NO_INDEX SIZE_MAX

typedef enum gui_list_item_flags gui_list_item_flags;
typedef enum gui_list_move gui_list_move;
typedef struct gui_list_item gui_list_item;
typedef struct gui_list gui_list;
typedef int(*gui_list_item_source)(size_t index,gui_list_item*item,void*opaque);
typedef void(*gui_list_action)(
	gui_list*list,size_t index,const gui_list_item*item,void*opaque
);

enum gui_list_item_flags{
	GUI_LIST_ITEM_DISABLED=1U<<0,
	GUI_LIST_ITEM_SEPARATOR=1U<<1,
	GUI_LIST_ITEM_CHECKED=1U<<2,
};

enum gui_list_move{
	GUI_LIST_MOVE_FIRST,
	GUI_LIST_MOVE_PREVIOUS,
	GUI_LIST_MOVE_NEXT,
	GUI_LIST_MOVE_LAST,
	GUI_LIST_MOVE_PAGE_UP,
	GUI_LIST_MOVE_PAGE_DOWN,
};

struct gui_list_item{
	const char*label;
	size_t label_length;
	const char*detail;
	size_t detail_length;
	uint32_t flags;
	uintptr_t value;
};

struct gui_list{
	const gui_list_item*items;
	size_t count;
	size_t selected;
	size_t hovered;
	uint32_t row_height;
	gui_scroll_view scroll;
	gui_list_item_source source;
	void*source_opaque;
	bool pointer_pressed;
	bool touch_active;
	uint32_t touch_slot;
	size_t pressed_index;
	gui_list_action action;
	void*opaque;
};

extern int gui_list_init(
	gui_list*list,const gui_list_item*items,size_t count,uint32_t row_height
);
extern int gui_list_init_virtual(
	gui_list*list,size_t count,uint32_t row_height,
	gui_list_item_source source,void*opaque
);
extern int gui_list_set_items(gui_list*list,const gui_list_item*items,size_t count);
extern int gui_list_set_source(
	gui_list*list,size_t count,gui_list_item_source source,void*opaque
);
extern int gui_list_get_item(
	const gui_list*list,size_t index,gui_list_item*item
);
extern int gui_list_set_viewport(gui_list*list,uint64_t width,uint64_t height);
extern bool gui_list_item_available(const gui_list_item*item);
extern int gui_list_select(gui_list*list,size_t index);
extern int gui_list_move_selection(gui_list*list,gui_list_move move);
extern int gui_list_reveal_selection(gui_list*list);
extern int gui_list_index_at(
	const gui_list*list,const gui_rect*frame,gui_point point,size_t*index
);
extern int gui_list_set_hover(gui_list*list,const gui_rect*frame,gui_point point);
extern int gui_list_visible_range(
	const gui_list*list,size_t*first,size_t*last
);
extern int gui_list_handle_event(
	gui_list*list,const gui_rect*frame,const gui_input_event*event
);
extern void gui_list_cancel_input(gui_list*list);
extern int gui_list_activate(gui_list*list,size_t index);
extern int gui_list_draw(
	gui_canvas*canvas,gui_list*list,const gui_rect*frame,
	const gui_font*font,const gui_theme*theme
);

#ifdef __cplusplus
}
#endif

#endif
