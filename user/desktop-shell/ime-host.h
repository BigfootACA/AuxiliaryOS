/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_IME_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_IME_H

#include<gui/lvgl-window.h>
#include<gui/wm-client.h>
#include<gui/shell-prefs.h>
#include"controller-keyboard.h"
#include<lvgl.h>
#include<stdbool.h>
#include<stdint.h>

#define SHELL_IME_CONTROLLER_KEYS DESKTOP_SHELL_CONTROLLER_MAX_ITEMS
#define SHELL_IME_STATUS_RETRY_MS 100U

typedef struct shell_ime shell_ime;
extern bool shell_ime_window_role_allowed(void);

/* True when a changed or delayed WM status read should run now. */
extern bool shell_ime_status_due(
	bool watching,uint32_t*pending,uint32_t watch,uint64_t retry_after,
	uint64_t now
);
extern uint64_t shell_ime_status_retry_after(uint64_t now);
typedef int(*shell_ime_status_read_fn)(void*opaque,gui_wm_ime_status*status);
extern int shell_ime_status_read(void*opaque,gui_wm_ime_status*status);
extern int shell_ime_status_fetch(
	bool watching,uint32_t*pending,uint32_t watch,uint64_t*retry_after,
	uint64_t now,shell_ime_status_read_fn read,void*opaque,
	gui_wm_ime_status*status
);

struct shell_ime{
	aux_lv_window*window;
	lv_obj_t *extra_bar;
	lv_obj_t *ctrl_btn;
	lv_obj_t *alt_btn;
	lv_obj_t*keyboard;
	lv_obj_t*textarea;
	const char*wm_path;
	unsigned output;
	uint32_t dpi;
	uint32_t height;
	uint32_t width;
	uint32_t y;
	unsigned columns;
	unsigned rows;
	bool visible;
	bool rendered;
	bool controller;
	bool show_extra_bar;
	bool theme_set;
	shell_prefs_theme theme;
	bool upper;
	bool symbols;
	bool mod_ctrl;
	bool mod_alt;
	size_t selected;
	lv_obj_t*keys[SHELL_IME_CONTROLLER_KEYS];
	lv_obj_t*test_screen;
	lv_display_t*test_display;
	void*test_buffer;
	uint32_t target_window;
	uint64_t target_birth;
	unsigned char consumed[KEY_MAX+1U];
	const desktop_shell_controller_profile*controller_profile;
	desktop_shell_controller_session controller_session;
};

extern int shell_ime_open(
	shell_ime*ime,unsigned output,uint32_t dpi,uint32_t width,uint32_t height,
	uint32_t y,const char*wm_path,bool controller
);
extern void shell_ime_close(shell_ime*ime);
extern void shell_ime_prewarm(shell_ime*ime);
extern void shell_ime_show(shell_ime*ime,uint32_t target_window,uint64_t birth);
extern void shell_ime_hide(shell_ime*ime);
extern int shell_ime_poll(shell_ime*ime,int timeout_ms);
extern void shell_ime_set_geometry(
	shell_ime*ime,uint32_t width,uint32_t height,uint32_t y
);
extern void shell_ime_set_terminal(shell_ime *ime, bool terminal);
extern void shell_ime_sync_theme(shell_ime *ime);
extern void shell_ime_controller_test_event(
	shell_ime*ime,uint16_t code,int32_t value,uint32_t source_kind
);
extern void shell_ime_controller_test_focus_lost(shell_ime*ime);
extern bool shell_ime_controller_test_show(shell_ime*ime,uint32_t target);
extern bool shell_ime_controller_test_select(shell_ime*ime,size_t index);
extern bool shell_ime_controller_test_geometry(
	shell_ime*ime,uint32_t width,uint32_t height
);
extern bool shell_ime_controller_test_build(
	shell_ime*ime,uint32_t width,uint32_t height
);
extern void shell_ime_controller_test_destroy(shell_ime*ime);
extern int32_t shell_ime_controller_test_scroll_y(const shell_ime*ime);
extern bool shell_ime_controller_test_activate(shell_ime*ime,size_t index);

#endif
