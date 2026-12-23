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
	uint32_t font_px;
	bool pinch_active;
	uint32_t pinch_start_dist;
	uint32_t pinch_start_px;
	int64_t tap_x;
	int64_t tap_y;
	bool tap_candidate;
	/* The grid as it is drawn, built once per change rather than once per stripe. */
	gui_terminal view_cells;
	bool view_valid;
	gui_terminal_cell *peek_row;
	size_t peek_columns;
	bool peek_valid;
	gui_terminal_cell *prev_cells;
	size_t prev_cell_count;
	lv_area_t handles[2];
	unsigned handle_count;
	int32_t pad;
	char run[TERMINAL_RUN_BYTES];
	char *text_arena;
	size_t text_arena_cap;
	size_t text_arena_used;
	char wm_socket[sizeof(WM_BUS_PREFIX)+16];
	shell_prefs_theme theme;
	char theme_pack[SHELL_PREFS_THEME_PACK_MAX];
	uint64_t ticked;
	uint64_t rendered_generation;
	uint64_t accessibility_due_ms;
	uint64_t last_a11y_ms;
	uint64_t activity_burst_until_ms;
	int64_t drawn_pos_px;
	int64_t drawn_scroll_pixels;
	uint64_t drawn_history_sequence;
	uint64_t drawn_top;
	size_t drawn_cols;
	size_t drawn_rows;
	size_t drawn_cursor_row;
	int error;
	bool started;
	bool presented;
	bool drawn_valid;
	bool drawn_cursor_visible;
	bool drawn_had_history;
	bool accessibility_dirty;
	bool pointer_captured;
	bool ime_visible;
	bool again;
	bool prefs_due;
	/* The shell lays windows out as a phone's: Back sends this one to the background. */
	bool phone;
	/* The grid sits in a host's window, which has the bar, the dialogs and the loop. */
	bool embedded;
	/* Says the output to a reader where the host publishes the accessibility tree. */
	lv_obj_t*reader;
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

/* The grid alone, as a child of parent in a host's window: the widget, or NULL and errno. */
extern lv_obj_t*terminal_ui_embed(terminal_ui*ui,lv_obj_t*parent);
/* The host's widgets for the title and for Find: bar, field, text, caret, status and the three buttons. */
extern void terminal_ui_embed_chrome(
	terminal_ui*ui,lv_obj_t*title,lv_obj_t*const search[5],lv_obj_t*const buttons[3]
);
/* After terminal_app_init_model: the window, the cell size and the colours. */
extern void terminal_ui_embed_model(terminal_ui*ui);
/* Starts the command at the grid's size, or at the requested one when fit is false. */
extern int terminal_ui_embed_start(terminal_ui*ui,bool fit);
/* One input event of the host's window: true when the grid took it. */
extern bool terminal_ui_embed_input(terminal_ui*ui,const struct window_event*event);
/* Draws what changed and follows the keyboard: 1 while there is more to do later, else 0, or -1 and errno. */
extern int terminal_ui_embed_sync(terminal_ui*ui);
/* Larger or smaller text by delta pixels. */
extern void terminal_ui_embed_zoom(terminal_ui*ui,int delta);
/* Back puts Find away: true when it was open. */
extern bool terminal_ui_embed_back(terminal_ui*ui);
/* The window went to the background: no input is held and no keyboard shows. */
extern void terminal_ui_embed_hide(terminal_ui*ui);
/* It is in front again. */
extern void terminal_ui_embed_show(terminal_ui*ui);
/* The output the host's window is on. */
extern unsigned terminal_ui_embed_output(const terminal_ui*ui);
/* Lets go of the grid's memory; the widgets are the host's. */
extern void terminal_ui_embed_release(terminal_ui*ui);

#endif
