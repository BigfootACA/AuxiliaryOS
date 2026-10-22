/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_TERMINAL_PRIVATE_H
#define AUXILIARYOS_USER_TERMINAL_PRIVATE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<gui/canvas.h>
#include<gui/scroll.h>
#include<gui/terminal.h>
#include<gui/theme.h>
#include<gui/window-client.h>
#include<poll.h>
#include<sys/types.h>
#include<termios.h>

#define TERMINAL_DEFAULT_COLUMNS 100U
#define TERMINAL_DEFAULT_ROWS 32U
#define TERMINAL_DEFAULT_SCROLLBACK 1024U
#define TERMINAL_MAX_COLUMNS GUI_TERMINAL_MAX_COLUMNS
#define TERMINAL_MAX_ROWS 4096U
#define TERMINAL_MAX_SCROLLBACK 65536U
#define TERMINAL_PADDING 8U
#define TERMINAL_INPUT_LIMIT 65536U
#define TERMINAL_SEARCH_LIMIT 4096U
#define TERMINAL_ACCESSIBILITY_TEXT_MAX 65536U
#define TERMINAL_ACCESSIBILITY_NODE_COUNT 8U
#define TERMINAL_ACCESSIBILITY_ROOT_ID UINT64_C(1)
#define TERMINAL_ACCESSIBILITY_WINDOW_ID UINT64_C(2)
#define TERMINAL_ACCESSIBILITY_TERMINAL_ID UINT64_C(3)
#define TERMINAL_ACCESSIBILITY_SEARCH_GROUP_ID UINT64_C(4)
#define TERMINAL_ACCESSIBILITY_SEARCH_FIELD_ID UINT64_C(5)
#define TERMINAL_ACCESSIBILITY_SEARCH_PREVIOUS_ID UINT64_C(6)
#define TERMINAL_ACCESSIBILITY_SEARCH_NEXT_ID UINT64_C(7)
#define TERMINAL_ACCESSIBILITY_SEARCH_CLOSE_ID UINT64_C(8)

typedef struct terminal_backend_ops terminal_backend_ops;
typedef struct terminal_config terminal_config;
typedef struct terminal_selection_point terminal_selection_point;
typedef struct terminal_search_layout terminal_search_layout;
typedef struct terminal_app terminal_app;

typedef enum terminal_search_target{
	TERMINAL_SEARCH_TARGET_NONE,
	TERMINAL_SEARCH_TARGET_BAR,
	TERMINAL_SEARCH_TARGET_FIELD,
	TERMINAL_SEARCH_TARGET_PREVIOUS,
	TERMINAL_SEARCH_TARGET_NEXT,
	TERMINAL_SEARCH_TARGET_CLOSE,
}terminal_search_target;

struct terminal_backend_ops{
	pid_t(*spawn)(
		void*opaque,int*master,const struct winsize*winsize,
		const char*path,char*const argv[]
	);
	ssize_t(*read)(void*opaque,int fd,void*buffer,size_t length);
	ssize_t(*write)(void*opaque,int fd,const void*buffer,size_t length);
	int(*resize)(void*opaque,int fd,const struct winsize*winsize);
	int(*close)(void*opaque,int fd);
	int(*poll)(void*opaque,struct pollfd*fds,nfds_t count,int timeout_ms);
	pid_t(*wait)(void*opaque,pid_t child,int*status,int options);
	int(*signal_group)(void*opaque,pid_t group,int signal_number);
};

struct terminal_config{
	const terminal_backend_ops*backend;
	void*backend_opaque;
	const gui_window_client_ops*window_ops;
	void*window_opaque;
	const char*command;
	char*const*arguments;
	unsigned output;
	size_t columns;
	size_t rows;
	size_t scrollback_rows;
};

struct terminal_selection_point{
	uint64_t line;
	size_t column;
};

struct terminal_search_layout{
	gui_rect bar;
	gui_rect field;
	gui_rect previous;
	gui_rect next;
	gui_rect close;
};

struct terminal_app{
	const terminal_backend_ops*backend;
	void*backend_opaque;
	const char*command;
	char*const*arguments;
	/*
	 * The surface the terminal draws in. The canvas front end owns window and
	 * paints canvas; an LVGL front end points client at its own window instead.
	 */
	gui_window_client window;
	gui_window_client*client;
	gui_canvas canvas;
	gui_terminal screen;
	gui_terminal_cell*screen_cells;
	gui_terminal_cell*alternate_cells;
	gui_terminal_cell*view_cells;
	gui_terminal_cell*history_cells;
	gui_accessibility_node accessibility_nodes[TERMINAL_ACCESSIBILITY_NODE_COUNT];
	gui_accessibility_tree accessibility_tree;
	char*accessibility_text;
	size_t accessibility_text_capacity;
	size_t accessibility_text_length;
	size_t history_capacity;
	size_t history_start;
	size_t history_count;
	size_t view_offset;
	uint64_t history_sequence;
	gui_rect terminal_frame;
	/* The whole surface and the search bar in it, as the front end last laid them out. */
	gui_rect surface;
	terminal_search_layout search_layout;
	const gui_font*font;
	/* One cell of the grid in surface pixels; pointer hits and the geometry use these. */
	uint32_t cell_width;
	uint32_t cell_height;
	gui_theme theme;
	gui_scroll_axis_input wheel_input;
	uint8_t*input_buffer;
	char title[GUI_TERMINAL_TITLE_MAX];
	size_t input_offset;
	size_t input_length;
	size_t input_capacity;
	char*clipboard;
	size_t clipboard_length;
	uint64_t clipboard_generation;
	char*search_query;
	size_t search_length;
	size_t search_capacity;
	terminal_selection_point selection_anchor;
	terminal_selection_point selection_focus;
	terminal_selection_point search_match_first;
	terminal_selection_point search_match_last;
	uint64_t cookie;
	pid_t child;
	int child_status;
	int pty_fd;
	uint32_t selection_slot;
	uint32_t search_pointer_slot;
	uint8_t pointer_buttons;
	terminal_search_target search_pointer_target;
	unsigned output;
	size_t requested_columns;
	size_t requested_rows;
	bool initialized;
	bool running;
	bool window_alive;
	bool child_running;
	bool child_status_valid;
	bool pty_eof;
	bool dirty;
	bool title_is_default;
	bool focused;
	bool shift;
	bool control;
	bool alt;
	bool meta;
	bool caps_lock;
	bool selecting;
	bool selection_valid;
	bool touch_selecting;
	bool search_active;
	bool search_match_valid;
	bool search_not_found;
	bool search_pointer_down;
	bool search_pointer_touch;
};

extern const terminal_backend_ops terminal_posix_backend;

/* Everything but the drawing: the window, font and cell size are the front end's. */
extern int terminal_app_init_model(terminal_app*app,const terminal_config*config);
/* Size the screen and start the command on a new pseudo-terminal. */
extern int terminal_app_start(terminal_app*app,size_t columns,size_t rows);
/* Read, write and reap for the pseudo-terminal after poll reported revents on it. */
extern int terminal_app_service_pty(terminal_app*app,short revents);
extern int terminal_app_resize_pty(terminal_app*app);
extern int terminal_app_build_view(terminal_app*app,gui_terminal*view);

extern int terminal_app_init(terminal_app*app,const terminal_config*config);
extern int terminal_app_open(terminal_app*app);
extern int terminal_app_step(terminal_app*app,int timeout_ms);
extern int terminal_app_destroy(terminal_app*app);
extern void terminal_app_request_stop(terminal_app*app);
extern bool terminal_app_wants_ime(const terminal_app*app);
extern int terminal_app_exit_status(const terminal_app*app);
extern int terminal_app_locale_changed(terminal_app*app);
extern void terminal_app_apply_palette_to(gui_terminal*screen,const gui_theme*theme);
extern void terminal_app_apply_palette(terminal_app*app);
extern bool terminal_app_theme_changed(terminal_app*app);

extern int terminal_app_resize_screen(
	terminal_app*app,size_t columns,size_t rows
);
extern int terminal_app_feed_output(
	terminal_app*app,const void*data,size_t length
);
extern int terminal_app_render(terminal_app*app);
extern int terminal_accessibility_build(terminal_app*app);
extern int terminal_accessibility_publish(terminal_app*app);
extern int terminal_accessibility_handle_event(
	terminal_app*app,const struct window_event*event
);
extern int terminal_app_scroll(terminal_app*app,int64_t rows);
extern int terminal_app_selection_begin(
	terminal_app*app,int64_t x,int64_t y,uint32_t slot,bool touch
);
extern int terminal_app_selection_update(
	terminal_app*app,int64_t x,int64_t y,uint32_t slot,bool touch
);
extern int terminal_app_selection_end(
	terminal_app*app,int64_t x,int64_t y,uint32_t slot,bool touch
);
extern void terminal_app_selection_cancel(terminal_app*app);
extern int terminal_app_copy_selection(terminal_app*app);
extern bool terminal_selection_available(const terminal_app*app);
extern void terminal_selection_bounds(
	const terminal_app*app,terminal_selection_point*first,
	terminal_selection_point*last
);
extern const gui_terminal_cell*terminal_line_at(
	const terminal_app*app,uint64_t sequence
);

extern int terminal_input_reserve(terminal_app*app,size_t length);
extern int terminal_app_queue_input(
	terminal_app*app,const void*data,size_t length
);
extern int terminal_app_flush_input(terminal_app*app);
extern int terminal_app_paste(terminal_app*app);
extern int terminal_app_clipboard_refresh(terminal_app*app);
extern int terminal_app_key(terminal_app*app,uint16_t code,int32_t value);
extern void terminal_app_keyboard_reset(terminal_app*app);
extern int terminal_app_pointer_event(
	terminal_app*app,const struct window_event*event
);
extern int terminal_app_touch_event(
	terminal_app*app,const struct window_event*event
);

extern int terminal_app_search_begin(terminal_app*app);
extern void terminal_app_search_close(terminal_app*app);
extern int terminal_app_search_insert(
	terminal_app*app,const char*text,size_t length
);
extern int terminal_app_search_backspace(terminal_app*app);
extern int terminal_app_search_clear(terminal_app*app);
extern int terminal_app_search_next(terminal_app*app,bool previous);
extern int terminal_app_search_refresh(terminal_app*app);
extern void terminal_search_layout_build(
	const terminal_app*app,terminal_search_layout*layout
);
extern int terminal_app_search_input(
	terminal_app*app,const struct window_event*event
);
extern int terminal_app_search_render(terminal_app*app);

extern int terminal_app_handle_event(
	terminal_app*app,const struct window_event*event
);
extern int terminal_app_configure_window(terminal_app*app,bool remap);

#endif
