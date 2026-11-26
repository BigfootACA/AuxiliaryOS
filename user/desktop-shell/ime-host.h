/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_IME_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_IME_H

#include<gui/lvgl-window.h>
#include<gui/shell-prefs.h>
#include"controller-keyboard.h"
#include<lvgl.h>
#include<stdbool.h>
#include<stdint.h>

#define SHELL_IME_CONTROLLER_KEYS DESKTOP_SHELL_CONTROLLER_MAX_ITEMS

typedef struct shell_ime shell_ime;

struct shell_ime{
	aux_lv_window*window;
	lv_obj_t*keyboard;
	lv_obj_t*textarea;
	const char*wm_path;
	unsigned output;
	uint32_t dpi;
	uint32_t height;
	uint32_t width;
	uint32_t y;
	bool visible;
	bool controller;
	bool upper;
	bool symbols;
	size_t selected;
	lv_obj_t*keys[SHELL_IME_CONTROLLER_KEYS];
	uint32_t target_window;
	const desktop_shell_controller_profile*controller_profile;
	desktop_shell_controller_session controller_session;
};

extern int shell_ime_open(
	shell_ime*ime,unsigned output,uint32_t dpi,uint32_t width,uint32_t height,
	uint32_t y,const char*wm_path,bool controller
);
extern void shell_ime_close(shell_ime*ime);
extern void shell_ime_show(shell_ime*ime,uint32_t target_window,uint64_t birth);
extern void shell_ime_hide(shell_ime*ime);
extern int shell_ime_poll(shell_ime*ime,int timeout_ms);
extern void shell_ime_set_geometry(
	shell_ime*ime,uint32_t width,uint32_t height,uint32_t y
);

#endif
