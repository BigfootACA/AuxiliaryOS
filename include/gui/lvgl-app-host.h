/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * The LVGL host the built-in applications run in.
 */

#ifndef AUXILIARYOS_GUI_LVGL_APP_HOST_H
#define AUXILIARYOS_GUI_LVGL_APP_HOST_H

#include<gui/i18n.h>
#include<gui/lvgl-window.h>
#include<gui/saved-state.h>
#include<gui/shell-prefs.h>
#include<lvgl.h>
#include<stdbool.h>
#include<stdint.h>
#include<sys/window.h>

typedef void(*aux_lv_app_build_fn)(lv_obj_t*screen,void*opaque);
typedef int(*aux_lv_app_event_fn)(const struct window_event*event,void*opaque);
/* Called once when the run ends, before its window is destroyed. */
typedef void(*aux_lv_app_cleanup_fn)(void*opaque);
/* Called synchronously after a frame and its accessibility were published. */
typedef void(*aux_lv_app_present_fn)(uint64_t frame,void*opaque);
/* Called before a rebuild when the saved shell theme changed. */
typedef void(*aux_lv_app_theme_fn)(shell_prefs_theme kind,void*opaque);
/* What Back did in the app. */
enum aux_lv_app_back_result{
	/* Nothing here to go back from: a phone sends the window to the background. */
	AUX_LV_APP_BACK_UNHANDLED,
	/* The app went back a step itself, as from a subpage to its parent. */
	AUX_LV_APP_BACK_HANDLED,
	/* The app is done, as a full-screen tool is when left. */
	AUX_LV_APP_BACK_QUIT,
};
typedef enum aux_lv_app_back_result(*aux_lv_app_back_fn)(void*opaque);
/* False keeps the window, as with work that is not saved; true ends the run. */
typedef bool(*aux_lv_app_close_fn)(void*opaque);
/* Called once per event-loop turn; a negative result ends the run. */
typedef int(*aux_lv_app_tick_fn)(void*opaque);
/* Called when the window activity lifecycle changes (WINDOW_ACTIVITY_*). */
typedef void (*aux_lv_app_activity_fn)(uint32_t state, void *opaque);
/* Populates state_map for durable checkpointing; return 0 to persist. */
typedef int (*aux_lv_app_save_state_fn)(ipcbus_value *state_map, void *opaque);
/* Restores persisted state before the initial build(). */
typedef void (*aux_lv_app_restore_state_fn)(
	const ipcbus_value *state_map, void *opaque
);

enum aux_lv_app_event_result{
	AUX_LV_APP_EVENT_NONE,
	AUX_LV_APP_EVENT_REDRAW,
	AUX_LV_APP_EVENT_QUIT,
	/* The widgets must not see this input; nothing to draw yet. */
	AUX_LV_APP_EVENT_CONSUMED,
};

struct aux_lv_app_host{
	unsigned output;
	/* Output pixels; aux_lv_app_output_dpi() gives the density to size them for. */
	uint32_t width;
	uint32_t height;
	uint32_t dpi;
	int64_t x;
	int64_t y;
	/* The program's gettext domain, and its title as written in its catalog. */
	const char*domain;
	const char*title;
	/* Stable desktop-entry identity copied into the WM window list. */
	const char*application;
	bool once;
	/* The whole output with no frame, as a test pattern takes it; width and height give its size. */
	bool fullscreen;
	/* Alpha-blended borderless surface, e.g. modal choosers over another app. */
	bool transparent;
	/* Kernel-validated placement declaration; zero uses the normal app default. */
	uint32_t capabilities;
	/* Optional window transport override; NULL uses the normal IPC transport. */
	const gui_window_client_ops*window_ops;
	void*window_ops_opaque;
	/* A touch-only fullscreen surface must not take keyboard focus. */
	bool no_keyboard_focus;
	/* Makes the widgets on screen; LVGL draws them and runs their input and timers. */
	aux_lv_app_build_fn build;
	aux_lv_app_event_fn event;
	aux_lv_app_cleanup_fn cleanup;
	aux_lv_app_present_fn present;
	aux_lv_app_theme_fn theme_changed;
	/*
	 * Back with nowhere left to go inside the app, or no back here at all,
	 * sends a phone's window to the background, as Android does.
	 */
	aux_lv_app_back_fn back;
	/* With this the user's close of a visible window asks the app; without it the window just goes. */
	aux_lv_app_close_fn close_request;
	void*opaque;
	aux_lv_app_tick_fn tick;
	/* The tick only answers what woke the loop; otherwise it also runs once a second. */
	bool tick_on_event;
	/* Also tick a window that is not resumed or mapped, for a host with a wake fd. */
	bool tick_hidden;
	aux_lv_app_activity_fn activity_changed;
	/* Positive schema enables automatic gui_saved_state checkpointing. */
	int64_t state_schema;
	aux_lv_app_save_state_fn save_state;
	aux_lv_app_restore_state_fn restore_state;
};

extern int aux_lv_app_run(const struct aux_lv_app_host*host);
/* Ends aux_lv_app_run once the event at hand is done, as a Close button in the app does. */
extern void aux_lv_app_request_quit(void);
/* Request one present from a host tick without exposing LVGL to the caller. */
extern void aux_lv_app_request_redraw(void);
/*
 * The density an app on output draws at, the configured one or else what the
 * output reports; caps receives the output's size, zeroed when it cannot be read.
 */
extern uint32_t aux_lv_app_output_dpi(unsigned output,uint32_t configured,gui_window_caps*caps);

#endif
