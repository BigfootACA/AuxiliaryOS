/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Minimal shared LVGL host used by built-in apps during the toolkit migration.
 */

#ifndef AUXILIARYOS_GUI_LVGL_APP_HOST_H
#define AUXILIARYOS_GUI_LVGL_APP_HOST_H

#include<gui/lvgl-window.h>
#include<lvgl.h>
#include<stdbool.h>
#include<stdint.h>

typedef void(*aux_lv_app_build_fn)(lv_obj_t*screen,void*opaque);
typedef void(*aux_lv_app_blit_fn)(uint32_t*fb,uint32_t width,uint32_t height,void*opaque);
typedef bool(*aux_lv_app_click_fn)(int32_t x,int32_t y,void*opaque);

struct aux_lv_app_host{
	unsigned output;
	uint32_t width;
	uint32_t height;
	uint32_t dpi;
	int64_t x;
	int64_t y;
	const char*title;
	bool once;
	aux_lv_app_build_fn build;
	aux_lv_app_blit_fn blit;
	aux_lv_app_click_fn click;
	void*opaque;
};

extern int aux_lv_app_run(const struct aux_lv_app_host*host);

#endif
