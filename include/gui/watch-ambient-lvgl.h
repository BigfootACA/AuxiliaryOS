/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_WATCH_AMBIENT_LVGL_H
#define AUXILIARYOS_GUI_WATCH_AMBIENT_LVGL_H

#include<gui/lvgl-window.h>
#include<gui/watch-ambient.h>
#include<lvgl.h>
#include<pthread.h>

typedef struct gui_watch_ambient_lvgl_binding gui_watch_ambient_lvgl_binding;
typedef struct gui_watch_ambient_lvgl_owner gui_watch_ambient_lvgl_owner;
typedef int(*gui_watch_ambient_draw_fn)(
	void*opaque,lv_obj_t*screen,const gui_watch_ambient_event*event,uint32_t background_argb
);
typedef int(*gui_watch_ambient_screen_power_fn)(void*opaque,bool on);
typedef int(*gui_watch_ambient_brightness_get_fn)(void*opaque,uint32_t*level);
typedef int(*gui_watch_ambient_brightness_set_fn)(void*opaque,uint32_t level);

struct gui_watch_ambient_lvgl_binding{
	aux_lv_window*window;
	gui_watch_ambient_draw_fn draw;
	gui_watch_ambient_screen_power_fn screen_power;
	gui_watch_ambient_brightness_get_fn get_brightness;
	gui_watch_ambient_brightness_set_fn set_brightness;
	gui_watch_ambient_screen_power_fn panel_power;
	void*opaque;
	void*power_opaque;
	uint32_t brightness;
	bool panel_on;
	bool keep_window_visible;
	bool image_scope_entered;
};

/* Bind a Watch scene to the real LVGL window, animation, GPU and screen hooks. */
extern int gui_watch_ambient_bind_lvgl(
	gui_watch_ambient_state*state,gui_watch_ambient_lvgl_binding*binding,
	aux_lv_window*window,gui_watch_ambient_draw_fn draw,
	gui_watch_ambient_screen_power_fn screen_power,void*opaque
);

/* Replace the fallback power hooks with the display power service contract. */
extern int gui_watch_ambient_lvgl_set_power_hooks(
	gui_watch_ambient_lvgl_binding*binding,
	gui_watch_ambient_brightness_get_fn get_brightness,
	gui_watch_ambient_brightness_set_fn set_brightness,
	gui_watch_ambient_screen_power_fn panel_power,void*opaque
);

struct gui_watch_ambient_lvgl_owner{
	uint32_t magic;
	gui_watch_ambient_state*state;
	gui_watch_ambient_lvgl_binding binding;
	gui_watch_ambient_ipc ipc;
	aux_lv_window*window;
	uint64_t deadline_generation;
	uint64_t next_deadline_ms;
	bool ipc_started;
	bool attached;
	pthread_t lvgl_thread;
	pthread_mutex_t command_lock;
	bool command_pending;
	gui_watch_ambient_input command_action;
	uint64_t command_now_ms;
	uint64_t command_generation;
};

/* The owner serializes enter, wake, screen power and teardown on the LVGL thread. */
extern int gui_watch_ambient_lvgl_owner_start(
	gui_watch_ambient_lvgl_owner*owner,gui_watch_ambient_state*state,
	aux_lv_window*window,gui_watch_ambient_draw_fn draw,
	gui_watch_ambient_screen_power_fn screen_power,void*opaque,
	int bus,uid_t authorized_uid
);
extern int gui_watch_ambient_lvgl_owner_enter(
	gui_watch_ambient_lvgl_owner*owner,uint64_t now_ms
);
extern int gui_watch_ambient_lvgl_owner_signal(
	gui_watch_ambient_lvgl_owner*owner,gui_watch_ambient_input signal,
	gui_watch_ambient_event*event
);
extern int gui_watch_ambient_lvgl_owner_poll(
	gui_watch_ambient_lvgl_owner*owner,uint64_t now_ms
);
extern int gui_watch_ambient_lvgl_owner_stop(gui_watch_ambient_lvgl_owner*owner);

#endif
