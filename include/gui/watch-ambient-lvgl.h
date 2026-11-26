/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_WATCH_AMBIENT_LVGL_H
#define AUXILIARYOS_GUI_WATCH_AMBIENT_LVGL_H

#include<gui/lvgl-window.h>
#include<gui/watch-ambient.h>
#include<lvgl.h>

typedef struct gui_watch_ambient_lvgl_binding gui_watch_ambient_lvgl_binding;
typedef int(*gui_watch_ambient_draw_fn)(
	void*opaque,lv_obj_t*screen,const gui_watch_ambient_event*event,uint32_t background_argb
);
typedef int(*gui_watch_ambient_screen_power_fn)(void*opaque,bool on);

struct gui_watch_ambient_lvgl_binding{
	aux_lv_window*window;
	gui_watch_ambient_draw_fn draw;
	gui_watch_ambient_screen_power_fn screen_power;
	void*opaque;
};

/* Bind a Watch scene to the real LVGL window, animation, GPU and screen hooks. */
extern int gui_watch_ambient_bind_lvgl(
	gui_watch_ambient_state*state,gui_watch_ambient_lvgl_binding*binding,
	aux_lv_window*window,gui_watch_ambient_draw_fn draw,
	gui_watch_ambient_screen_power_fn screen_power,void*opaque
);

#endif
