/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef USER_BOOTMENU_UI_H
#define USER_BOOTMENU_UI_H

#include"bootmenu-private.h"
#include<gui/lvgl-window.h>
#include<gui/theme.h>
#include<lvgl.h>
#include<sys/types.h>

typedef struct bootmenu_ui{
	unsigned output;
	uint32_t width;
	uint32_t height;
	uint32_t dpi;
	shell_prefs_theme theme;
	/* Seconds before the selected entry boots; negative waits for a choice. */
	int timeout;
	const char*default_id;
	aux_lv_window*window;
	lv_group_t*group;
	lv_obj_t*screen;
	lv_obj_t*page;
	lv_obj_t*status;
	lv_obj_t*boot_button;
	lv_obj_t**cards;
	lv_timer_t*countdown;
	gui_theme palette;
	bootmenu_list list;
	int32_t card_width;
	int32_t columns;
	size_t selected;
	size_t booting_index;
	pid_t child;
	int remaining;
	bool running;
	bool booting;
	bool boot_requested;
}bootmenu_ui;

extern int bootmenu_ui_run(bootmenu_ui*ui);
extern void bootmenu_ui_destroy(bootmenu_ui*ui);

#endif
