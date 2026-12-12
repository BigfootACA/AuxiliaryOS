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
	char name[BOOTMENU_ICON_MAX];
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
	const char*theme_pack;
	/* A window on the desktop, not the screen the session shows at boot. */
	bool app;
	/* Seconds before the selected entry boots; negative waits for a choice. */
	int timeout;
	const char*default_id;
	bootmenu_view_policy policy;
	bootmenu_view_policy cli_policy;
	char policy_order[BOOTMENU_TEXT_MAX*4U];
	char policy_hidden[BOOTMENU_TEXT_MAX*4U];
	char policy_next_id[BOOTMENU_TEXT_MAX];
	char cli_order[BOOTMENU_TEXT_MAX*4U];
	char cli_hidden[BOOTMENU_TEXT_MAX*4U];
	char cli_next_id[BOOTMENU_TEXT_MAX];
	aux_lv_window*window;
	lv_group_t*group;
	lv_obj_t*screen;
	lv_obj_t*page;
	lv_obj_t*entries;
	lv_obj_t*status;
	lv_obj_t*boot_button;
	lv_obj_t*back_button;
	char folder[BOOTMENU_ID_MAX];
	lv_obj_t**cards;
	/* Cards built so far; new entries come before their cards. */
	size_t card_count;
	/* What says there is nothing to boot, while bootmgrd has found nothing. */
	lv_obj_t*empty;
	/* bootmgrd's entries, watched; the generation last shown. */
	int entries_watch;
	uint64_t generation;
	/* The boot-time menu's logo, where the kernel's comes to rest. */
	lv_obj_t*logo;
	/* The theme's surface the boot-time menu fades in to, from black. */
	lv_color_t surface;
	gui_image*logo_image;
	lv_image_dsc_t logo_source;
	bootmenu_ui_icon icons[BOOTMENU_UI_ICONS];
	size_t icon_count;
	lv_timer_t*countdown;
	lv_timer_t*deferred_wakeup;
	lv_timer_t*continue_timeout;
	bootmenu_list list;
	size_t selected;
	/* What Boot was asked to start, for the status once it answers. */
	char booting_title[BOOTMENU_TEXT_MAX];
	char booting_id[BOOTMENU_ID_MAX];
	char boot_error[BOOTMENU_TEXT_MAX+128U];
	char one_shot_error[BOOTMENU_TEXT_MAX+128U];
	char entries_error[BOOTMENU_TEXT_MAX+128U];
	int remaining;
	bool running;
	bool booting;
	bool boot_requested;
	bool automatic_boot_requested;
	bool fallback_requested;
	bool entries_loaded;
	bool countdown_armed;
	bool next_consumed;
	/* The startup menu told bootmgrd that a user chose to control booting. */
	bool autoboot_cancelled;
	/* Someone picked an entry: new entries keep it selected rather than the default. */
	bool chosen;
	bool focus_programmatic;
	/* An invalid startup default has been reported and replaced with AuxiliaryOS. */
	bool default_fallback_warned;
	/* The desktop was chosen: the menu stays up until the session says a shell shows. */
	bool continuing;
	bool desktop_shown;
	int shown_watch;
	bool transitioning;
	bool transition_done;
}bootmenu_ui;

extern int bootmenu_ui_run(bootmenu_ui*ui);
extern void bootmenu_ui_destroy(bootmenu_ui*ui);
extern void bootmenu_ui_policy_copy(bootmenu_view_policy*target,
	char*order,char*hidden,char*next_id,const bootmenu_view_policy*source);
extern uint32_t bootmenu_view_focus_key(uint32_t key);
extern bool bootmenu_view_sync_focus(size_t selected,lv_obj_t*const*cards,
	struct lv_group_t*group,size_t count);

#endif
