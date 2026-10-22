/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Minimal shared LVGL host used by built-in apps during the toolkit migration.
 */

#ifndef AUXILIARYOS_GUI_LVGL_APP_HOST_H
#define AUXILIARYOS_GUI_LVGL_APP_HOST_H

#include<gui/lvgl-window.h>
#include<gui/shell-prefs.h>
#include<lvgl.h>
#include<stdbool.h>
#include<stdint.h>
#include<sys/window.h>

typedef void(*aux_lv_app_build_fn)(lv_obj_t*screen,void*opaque);
typedef void(*aux_lv_app_blit_fn)(uint32_t*fb,uint32_t width,uint32_t height,void*opaque);
typedef bool(*aux_lv_app_click_fn)(int32_t x,int32_t y,void*opaque);
typedef int(*aux_lv_app_event_fn)(const struct window_event*event,void*opaque);
/* Called before a rebuild when the saved shell theme changed. */
typedef void(*aux_lv_app_theme_fn)(shell_prefs_theme kind,void*opaque);

enum aux_lv_app_event_result{
	AUX_LV_APP_EVENT_NONE,
	AUX_LV_APP_EVENT_REDRAW,
	AUX_LV_APP_EVENT_QUIT,
};

struct aux_lv_app_host{
	unsigned output;
	/* Output pixels; aux_lv_app_output_dpi() gives the density to size them for. */
	uint32_t width;
	uint32_t height;
	uint32_t dpi;
	int64_t x;
	int64_t y;
	const char*title;
	bool once;
	/*
	 * LVGL draws the widgets build made and runs their input and timers;
	 * otherwise blit paints the window and LVGL only lays out the labels.
	 */
	bool live;
	aux_lv_app_build_fn build;
	aux_lv_app_blit_fn blit;
	aux_lv_app_click_fn click;
	aux_lv_app_event_fn event;
	aux_lv_app_theme_fn theme_changed;
	void*opaque;
};

extern int aux_lv_app_run(const struct aux_lv_app_host*host);
/*
 * The density an app on output draws at, the configured one or else what the
 * output reports; caps receives the output's size, zeroed when it cannot be read.
 */
extern uint32_t aux_lv_app_output_dpi(unsigned output,uint32_t configured,struct window_ioctl_caps*caps);

#endif
