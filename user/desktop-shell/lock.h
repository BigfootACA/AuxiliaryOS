/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_LOCK_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_LOCK_H

#include<gui/lvgl-window.h>
#include<gui/shell-prefs.h>
#include<lvgl.h>
#include<stdbool.h>
#include<stdint.h>

typedef struct shell_lock shell_lock;

struct shell_lock{
	aux_lv_window*window;
	lv_obj_t*root;
	lv_obj_t*clock;
	lv_obj_t*date;
	lv_obj_t*hint;
	lv_obj_t*pin_label;
	/* The keypad shows once a swipe asks for the PIN; the swipe prompt until then. */
	lv_obj_t*keypad;
	lv_obj_t*swipe;
	lv_timer_t*ticker;
	/* The user's wallpaper behind it all; the gradient of the screen shows without one. */
	lv_obj_t*backdrop;
	lv_image_dsc_t*backdrop_image;
	char pin_buf[16];
	bool unlocked_pending;
	bool pin_mode;
	bool active;
	int32_t drag_start_y;
	bool dragging;
	unsigned output;
	uint32_t dpi;
	shell_prefs*prefs;
};

extern int shell_lock_open(shell_lock*lock,unsigned output,uint32_t dpi,shell_prefs*prefs);
extern void shell_lock_close(shell_lock*lock);
/* Takes the picture over and frees it; NULL goes back to the gradient. */
extern void shell_lock_set_backdrop(shell_lock*lock,lv_image_dsc_t*image);
/* Draws the lock screen as it first shows, still hidden: the manager locks before it is seen. */
extern int shell_lock_prepare(shell_lock*lock);
extern int shell_lock_show(shell_lock*lock);
/* Lowered at once where no manager takes it away; one that does may still be showing it go. */
extern void shell_lock_hide(shell_lock*lock,bool lower);
extern int shell_lock_poll(shell_lock*lock,int timeout_ms);
extern bool shell_lock_consume_unlock(shell_lock*lock);
extern void shell_lock_refresh_i18n(shell_lock*lock);

#endif
