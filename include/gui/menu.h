/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_MENU_H
#define AUXILIARYOS_GUI_MENU_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<gui/font.h>
#include<gui/input.h>
#include<gui/list.h>
#include<gui/theme.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GUI_MENU_NO_INDEX SIZE_MAX

typedef enum gui_menu_close_reason gui_menu_close_reason;
typedef struct gui_menu gui_menu;
typedef gui_list_item gui_menu_item;
typedef gui_list_item_source gui_menu_item_source;
typedef void(*gui_menu_action)(
	gui_menu*menu,size_t index,const gui_menu_item*item,
	gui_menu_close_reason reason,void*opaque
);

enum gui_menu_close_reason{
	GUI_MENU_ACTIVATED,
	GUI_MENU_DISMISSED,
	GUI_MENU_CANCELLED,
};

enum{
	GUI_MENU_ITEM_DISABLED=GUI_LIST_ITEM_DISABLED,
	GUI_MENU_ITEM_SEPARATOR=GUI_LIST_ITEM_SEPARATOR,
	GUI_MENU_ITEM_CHECKED=GUI_LIST_ITEM_CHECKED,
};

struct gui_menu{
	gui_list list;
	gui_rect anchor;
	gui_rect bounds;
	gui_rect frame;
	uint32_t row_height;
	uint32_t minimum_width;
	bool open;
	bool dismiss_on_outside;
	bool pointer_pressed;
	bool touch_active;
	uint32_t touch_slot;
	gui_menu_action action;
	void*opaque;
};

extern int gui_menu_init(
	gui_menu*menu,const gui_menu_item*items,size_t count,uint32_t row_height
);
extern int gui_menu_init_virtual(
	gui_menu*menu,size_t count,uint32_t row_height,
	gui_menu_item_source source,void*opaque
);
extern int gui_menu_set_items(
	gui_menu*menu,const gui_menu_item*items,size_t count
);
extern int gui_menu_set_source(
	gui_menu*menu,size_t count,gui_menu_item_source source,void*opaque
);
extern int gui_menu_layout(
	gui_menu*menu,const gui_rect*anchor,const gui_rect*bounds,
	const gui_font*font,const gui_theme*theme
);
extern int gui_menu_open(
	gui_menu*menu,const gui_rect*anchor,const gui_rect*bounds,
	const gui_font*font,const gui_theme*theme
);
extern int gui_menu_dismiss(gui_menu*menu,gui_menu_close_reason reason);
extern bool gui_menu_is_open(const gui_menu*menu);
extern size_t gui_menu_selected(const gui_menu*menu);
extern size_t gui_menu_hovered(const gui_menu*menu);
extern int gui_menu_handle_event(gui_menu*menu,const gui_input_event*event);
extern int gui_menu_draw(
	gui_canvas*canvas,gui_menu*menu,const gui_font*font,const gui_theme*theme
);

#ifdef __cplusplus
}
#endif

#endif
