/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_TERMINAL_UI_H
#define AUXILIARYOS_USER_TERMINAL_UI_H

#include"terminal-private.h"
#include<gui/lvgl-window.h>
#include<gui/shell-prefs.h>
#include<gui/wm-client.h>
#include<lvgl.h>
#include<signal.h>

#define TERMINAL_RUN_BYTES 1024U

typedef struct terminal_ui terminal_ui;

/* The terminal in an LVGL window: the grid drawn cell by cell, Find as a Material search bar. */
struct terminal_ui{
	terminal_app app;
	aux_lv_window*window;
	lv_obj_t*screen;
	lv_obj_t*view;
	lv_obj_t*bar;
	lv_obj_t*title;
	lv_obj_t*serial_action;
	lv_obj_t*serial_dialog;
	lv_obj_t*serial_port;
	lv_obj_t*serial_baud;
	lv_obj_t*serial_error;
	lv_obj_t*search;
	lv_obj_t*search_field;
	lv_obj_t*search_text;
	lv_obj_t*search_caret;
	lv_obj_t*search_status;
	lv_obj_t*search_buttons[3];
	const lv_font_t*font;
	/* The grid as it is drawn, built once per change rather than once per stripe. */
	gui_terminal view_cells;
	bool view_valid;
	lv_area_t handles[2];
	unsigned handle_count;
	int32_t pad;
	char run[TERMINAL_RUN_BYTES];
	char wm_socket[sizeof(WM_BUS_PREFIX)+16];
	shell_prefs_theme theme;
	char theme_pack[SHELL_PREFS_THEME_PACK_MAX];
	uint64_t ticked;
	uint64_t rendered_generation;
	int error;
	bool started;
	bool presented;
	bool pointer_captured;
	bool ime_visible;
	bool again;
	bool prefs_due;
	/* The shell lays windows out as a phone's: Back sends this one to the background. */
	bool phone;
};

/* Set from a signal handler to end terminal_ui_run. */
extern volatile sig_atomic_t terminal_ui_stopping;

/*
 * Opens a window sized for the requested grid, centred on an output of caps'
 * size, after terminal_app_init_model: 0, or -1 and errno.
 */
extern int terminal_ui_open(terminal_ui*ui,uint32_t dpi,const gui_window_caps*caps,shell_prefs_theme theme);
/* Starts the command at the window's grid and shows the window. */
extern int terminal_ui_start(terminal_ui*ui);
/* Waits up to timeout_ms for the program or the window, then draws: 1 while running, 0 when done, -1 and errno. */
extern int terminal_ui_step(terminal_ui*ui,int timeout_ms);
extern int terminal_ui_run(terminal_ui*ui);
/* Ends the command and closes the window, keeping the exit status. */
extern int terminal_ui_close(terminal_ui*ui);

#endif
