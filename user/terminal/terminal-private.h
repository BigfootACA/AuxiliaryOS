/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_TERMINAL_PRIVATE_H
#define AUXILIARYOS_USER_TERMINAL_PRIVATE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<gui/accessibility.h>
#include<gui/geometry.h>
#include<gui/scroll.h>
#include<gui/terminal.h>
#include<gui/theme.h>
#include<gui/window-client.h>
#include<poll.h>
#include<sys/types.h>
#include<termios.h>
#include<libtsm.h>

#define TERMINAL_DEFAULT_COLUMNS 100U
#define TERMINAL_DEFAULT_ROWS 32U
#define TERMINAL_DEFAULT_SCROLLBACK 1024U
#define TERMINAL_MAX_COLUMNS GUI_TERMINAL_MAX_COLUMNS
#define TERMINAL_MAX_ROWS 4096U
#define TERMINAL_MAX_SCROLLBACK 65536U
#define TERMINAL_INPUT_LIMIT 65536U
#define TERMINAL_SEARCH_LIMIT 4096U
#define TERMINAL_ACCESSIBILITY_TEXT_MAX 65536U
#define TERMINAL_ACCESSIBILITY_NODE_COUNT 9U
#define TERMINAL_ACCESSIBILITY_ROOT_ID UINT64_C(1)
#define TERMINAL_ACCESSIBILITY_WINDOW_ID UINT64_C(2)
#define TERMINAL_ACCESSIBILITY_TERMINAL_ID UINT64_C(3)
#define TERMINAL_ACCESSIBILITY_SEARCH_GROUP_ID UINT64_C(4)
#define TERMINAL_ACCESSIBILITY_SEARCH_FIELD_ID UINT64_C(5)
#define TERMINAL_ACCESSIBILITY_SEARCH_PREVIOUS_ID UINT64_C(6)
#define TERMINAL_ACCESSIBILITY_SEARCH_NEXT_ID UINT64_C(7)
#define TERMINAL_ACCESSIBILITY_SEARCH_CLOSE_ID UINT64_C(8)
#define TERMINAL_ACCESSIBILITY_SERIAL_ID UINT64_C(9)
#define TERMINAL_SERIAL_PATH_MAX 256U
#define TERMINAL_SERIAL_BAUD_DEFAULT 115200U
#define TERMINAL_SERIAL_PORT_DEFAULT "/dev/ttyS0"

typedef struct terminal_backend_ops terminal_backend_ops;
typedef struct terminal_config terminal_config;
typedef struct terminal_selection_point terminal_selection_point;
typedef struct terminal_search_layout terminal_search_layout;
typedef struct terminal_app terminal_app;
typedef struct terminal_serial_settings terminal_serial_settings;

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
	int(*open_serial)(
		void*opaque,const char*path,unsigned baud,int*fd
	);
};

struct terminal_config{
	const terminal_backend_ops*backend;
	void*backend_opaque;
	const gui_window_client_ops*window_ops;
	void*window_opaque;
	const char*command;
	char*const*arguments;
	const char*serial_port;
	unsigned serial_speed;
	unsigned output;
	size_t columns;
	size_t rows;
	size_t scrollback_rows;
};

/*
 * The command line of the terminal over config's defaults: 0, 1 for --help,
 * -1 for a bad option and -2 for a bad serial port or baud rate. Strings stay argv's.
 */
extern int terminal_parse_options(int argc,char**argv,terminal_config*config);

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
	char serial_port[TERMINAL_SERIAL_PATH_MAX];
	unsigned serial_speed;
	/* What the front end opens its window through, and the window once it is open. */
	const gui_window_client_ops*window_ops;
	void*window_opaque;
	gui_window_client*client;
	/* Rendering cache; libtsm owns the live cells and history. */
	gui_terminal screen;
	struct tsm_screen*tsm;
	struct tsm_vte*vte;
	tsm_age_t age;
	bool*damage;
	int write_error;
	gui_terminal_cell*view_cells;
	gui_terminal_cell*line_cells;
	struct line*line_cache;
	uint64_t line_sequence;
	bool line_valid;
	gui_accessibility_node accessibility_nodes[TERMINAL_ACCESSIBILITY_NODE_COUNT];
	gui_accessibility_tree accessibility_tree;
	char*accessibility_text;
	size_t accessibility_text_capacity;
	size_t accessibility_text_length;
	size_t history_capacity;
	size_t history_count;
	size_t view_offset;
	uint64_t history_sequence;
	gui_rect terminal_frame;
	/* The serial action in the app bar, as the front end last laid it out. */
	gui_rect serial_action_frame;
	/* The whole surface and the search bar in it, as the front end last laid them out. */
	gui_rect surface;
	terminal_search_layout search_layout;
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
	uint8_t pointer_buttons;
	struct{
		uint32_t slot;
		int64_t x,y,start_x,start_y;
		bool down;
	}touch[2];
	uint64_t touch_time,touch_tick,tap_time;
	int64_t tap_x, tap_y, scroll_pixels, scroll_frac;
	int64_t velocity;
	bool touch_moved,touch_multi,handle_anchor,selection_handles;
	unsigned output;
	size_t requested_columns;
	size_t requested_rows;
	bool initialized;
	bool running;
	bool window_alive;
	bool child_running;
	bool child_status_valid;
	bool pty_eof;
	bool serial_mode;
	bool serial_request;
	bool dirty;
	bool content_mutated;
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
	/* The system clipboard refused a copy or paste; the front end says so once. */
	bool clipboard_failed;
};

extern const terminal_backend_ops terminal_posix_backend;

struct terminal_serial_settings{
	char port[TERMINAL_SERIAL_PATH_MAX];
	unsigned speed;
	bool save_status;
};

extern const unsigned terminal_serial_bauds[];
extern const size_t terminal_serial_baud_count;
extern int terminal_serial_open(void*opaque,const char*path,unsigned baud,int*fd);
extern bool terminal_serial_port_valid(const char*path);
extern bool terminal_serial_baud_valid(unsigned baud);
extern size_t terminal_serial_ports(
	char ports[][TERMINAL_SERIAL_PATH_MAX],size_t capacity
);
extern void terminal_serial_settings_init(terminal_serial_settings*settings);
extern void terminal_serial_settings_load(terminal_serial_settings*settings);
extern int terminal_serial_settings_save(const terminal_serial_settings*settings);

/* Everything but the drawing: the window, font and cell size are the front end's. */
extern int terminal_app_init_model(terminal_app*app,const terminal_config*config);
/*
 * A window event the model answers: keys, focus, accessibility, and pointer
 * input on the grid. 1 when an accessibility action was carried out.
 */
extern int terminal_app_handle_event(terminal_app*app,const struct window_event*event);
/* Input state that cannot be trusted after events were lost. */
extern void terminal_app_input_lost(terminal_app*app);
/* Size the screen and start the command on a new pseudo-terminal. */
extern int terminal_app_start(terminal_app*app,size_t columns,size_t rows);
/* Replaces the running command or serial session with a raw serial port. */
extern int terminal_app_open_serial(
	terminal_app*app,const char*path,unsigned baud
);
/* Read, write and reap for the pseudo-terminal after poll reported revents on it. */
extern int terminal_app_service_pty(terminal_app*app,short revents);
extern int terminal_app_resize_pty(terminal_app*app);
extern int terminal_app_build_view(terminal_app*app,gui_terminal*view);

extern int terminal_app_destroy(terminal_app*app);
extern void terminal_app_request_stop(terminal_app*app);
extern bool terminal_app_wants_ime(const terminal_app*app);
extern int terminal_app_exit_status(const terminal_app*app);
extern void terminal_app_apply_palette(terminal_app*app);
extern void terminal_app_sync_screen(terminal_app*app);
extern void terminal_app_selection_apply(terminal_app*app);
extern int terminal_app_touch_tick(terminal_app*app,uint64_t now);
extern uint64_t terminal_now_ms(void);

extern int terminal_app_resize_screen(
	terminal_app*app,size_t columns,size_t rows
);
extern int terminal_app_feed_output(
	terminal_app*app,const void*data,size_t length
);
/*
 * The rows in view as one UTF-8 string, owned by app: NULL and errno on failure.
 * A limit keeps the newest lines that fit in as many bytes; 0 keeps all.
 */
extern const char*terminal_accessibility_text(terminal_app*app,size_t limit);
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
	terminal_app*app,uint64_t sequence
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

#endif
