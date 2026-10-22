/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef USER_BOOTMENU_UI_H
#define USER_BOOTMENU_UI_H

#include"bootmenu-private.h"
#include<gui/image.h>
#include<gui/lvgl-window.h>
#include<gui/shell-prefs.h>
#include<lvgl.h>
#include<sys/types.h>

#define BOOTMENU_UI_ICONS 16U

/* An icon the cards share, rasterized once at the cards' size. */
typedef struct bootmenu_ui_icon{
	const char*name;
	gui_image*image;
	lv_image_dsc_t source;
}bootmenu_ui_icon;

typedef struct bootmenu_ui{
	unsigned output;
	int64_t x;
	int64_t y;
	uint32_t width;
	uint32_t height;
	uint32_t dpi;
	shell_prefs_theme theme;
	/* A window on the desktop, not the screen the session shows at boot. */
	bool app;
	/* Seconds before the selected entry boots; negative waits for a choice. */
	int timeout;
	const char*default_id;
	aux_lv_window*window;
	lv_group_t*group;
	lv_obj_t*screen;
	lv_obj_t*page;
	lv_obj_t*entries;
	lv_obj_t*status;
	lv_obj_t*boot_button;
	lv_obj_t**cards;
	/* Cards built so far; a scan adds entries before their cards. */
	size_t card_count;
	/* The boot-time menu's logo, where the kernel's comes to rest. */
	lv_obj_t*logo;
	gui_image*logo_image;
	lv_image_dsc_t logo_source;
	bootmenu_ui_icon icons[BOOTMENU_UI_ICONS];
	size_t icon_count;
	lv_timer_t*countdown;
	bootmenu_list list;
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
