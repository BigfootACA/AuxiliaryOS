/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_SYSTEM_MONITOR_PRIVATE_H
#define AUXILIARYOS_USER_SYSTEM_MONITOR_PRIVATE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/types.h>
#include<gui/accessibility.h>
#include<gui/canvas.h>
#include<gui/font.h>
#include<gui/scroll.h>
#include<gui/style.h>
#include<gui/theme.h>
#include<gui/window-client.h>
#include<sys/window.h>

#define SYSTEM_MONITOR_STORAGE_INITIAL_CAPACITY 64U
#define SYSTEM_MONITOR_ACCESSIBILITY_INITIAL_CAPACITY 64U
#define SYSTEM_MONITOR_NAME_MAX 64U
#define SYSTEM_MONITOR_COMMAND_MAX 192U
#define SYSTEM_MONITOR_ERROR_MAX 128U
#define SYSTEM_MONITOR_DEFAULT_INTERVAL_MS 1000U
#define SYSTEM_MONITOR_MIN_INTERVAL_MS 100U
#define SYSTEM_MONITOR_MAX_INTERVAL_MS 60000U
#define SYSTEM_MONITOR_TOUCH_SCROLL_THRESHOLD gui_style_px(8U)
#define SYSTEM_MONITOR_NO_INDEX SIZE_MAX
#define SYSTEM_MONITOR_HIT_NONE UINT32_MAX
#define SYSTEM_MONITOR_HIT_SORT_PID 1U
#define SYSTEM_MONITOR_HIT_SORT_CPU 2U
#define SYSTEM_MONITOR_HIT_SORT_MEMORY 3U
#define SYSTEM_MONITOR_HIT_SORT_NAME 4U
#define SYSTEM_MONITOR_HIT_FILTER 8U
#define SYSTEM_MONITOR_HIT_PAUSE 9U
#define SYSTEM_MONITOR_HIT_REFRESH 10U
#define SYSTEM_MONITOR_HIT_TERM 11U
#define SYSTEM_MONITOR_HIT_KILL 12U
#define SYSTEM_MONITOR_HIT_CANCEL 13U
#define SYSTEM_MONITOR_HIT_CONFIRM 14U
#define SYSTEM_MONITOR_ACCESSIBILITY_ROOT_ID UINT64_C(1)
#define SYSTEM_MONITOR_ACCESSIBILITY_WINDOW_ID UINT64_C(2)
#define SYSTEM_MONITOR_ACCESSIBILITY_SUMMARY_ID UINT64_C(3)
#define SYSTEM_MONITOR_ACCESSIBILITY_TOOLBAR_ID UINT64_C(4)
#define SYSTEM_MONITOR_ACCESSIBILITY_FILTER_ID UINT64_C(5)
#define SYSTEM_MONITOR_ACCESSIBILITY_TABLE_ID UINT64_C(6)
#define SYSTEM_MONITOR_ACCESSIBILITY_DETAILS_ID UINT64_C(7)
#define SYSTEM_MONITOR_ACCESSIBILITY_TOOLBAR_BASE UINT64_C(100)
#define SYSTEM_MONITOR_ACCESSIBILITY_PROCESS_BASE UINT64_C(0x0010000000000000)
#define SYSTEM_MONITOR_ACCESSIBILITY_DIALOG_ID UINT64_C(2000)
#define SYSTEM_MONITOR_ACCESSIBILITY_CANCEL_ID UINT64_C(2001)
#define SYSTEM_MONITOR_ACCESSIBILITY_CONFIRM_ID UINT64_C(2002)

typedef enum system_monitor_sort system_monitor_sort;
typedef enum system_monitor_confirmation system_monitor_confirmation;
typedef struct system_monitor_identity system_monitor_identity;
typedef struct system_monitor_process system_monitor_process;
typedef struct system_monitor_snapshot system_monitor_snapshot;
typedef struct system_monitor_backend_ops system_monitor_backend_ops;
typedef struct system_monitor_history system_monitor_history;
typedef struct system_monitor_model system_monitor_model;
typedef struct system_monitor_layout system_monitor_layout;
typedef struct system_monitor_config system_monitor_config;
typedef struct system_monitor_app system_monitor_app;
typedef struct system_monitor_accessibility system_monitor_accessibility;
typedef struct system_monitor_render_cache system_monitor_render_cache;
typedef struct system_monitor_render_plan system_monitor_render_plan;

enum system_monitor_sort{
	SYSTEM_MONITOR_SORT_CPU,
	SYSTEM_MONITOR_SORT_MEMORY,
	SYSTEM_MONITOR_SORT_PID,
	SYSTEM_MONITOR_SORT_NAME,
};

enum system_monitor_confirmation{
	SYSTEM_MONITOR_CONFIRM_NONE,
	SYSTEM_MONITOR_CONFIRM_TERM,
	SYSTEM_MONITOR_CONFIRM_KILL,
};

struct system_monitor_identity{
	pid_t pid;
	uint64_t start_ticks;
	uint64_t runtime_ticks;
	char name[SYSTEM_MONITOR_NAME_MAX];
};

struct system_monitor_process{
	system_monitor_identity identity;
	pid_t ppid;
	char state;
	uint64_t rss_kib;
	uint32_t cpu_basis_points;
	uint32_t memory_basis_points;
	char command[SYSTEM_MONITOR_COMMAND_MAX];
};

struct system_monitor_snapshot{
	system_monitor_process*processes;
	size_t process_count;
	size_t process_capacity;
	uint64_t captured_ms;
	uint64_t uptime_ms;
	uint64_t memory_total_kib;
	uint64_t memory_available_kib;
	uint64_t cpu_total_ticks;
	uint64_t cpu_busy_ticks;
	uint32_t load_milli[3];
	pid_t self_pid;
	unsigned cpu_count;
	unsigned runnable;
	bool cpu_ticks_valid;
	bool load_valid;
};

struct system_monitor_backend_ops{
	int(*snapshot)(void*opaque,system_monitor_snapshot*snapshot);
	int(*identity)(void*opaque,pid_t pid,system_monitor_identity*identity);
	int(*send_signal)(void*opaque,pid_t pid,int signal_number);
	int(*now_ms)(void*opaque,uint64_t*milliseconds);
};

struct system_monitor_history{
	pid_t pid;
	uint64_t start_ticks;
	uint64_t runtime_ticks;
};

struct system_monitor_model{
	const system_monitor_backend_ops*backend;
	void*backend_opaque;
	system_monitor_snapshot snapshot;
	system_monitor_snapshot pending;
	system_monitor_history*history;
	size_t*view;
	size_t history_count;
	size_t history_capacity;
	size_t view_count;
	size_t view_capacity;
	size_t selected_view;
	size_t first_visible;
	size_t visible_rows;
	uint64_t previous_captured_ms;
	uint64_t previous_cpu_total;
	uint64_t previous_cpu_busy;
	uint64_t refresh_generation;
	uint64_t next_refresh_ms;
	uint32_t interval_ms;
	uint32_t cpu_basis_points;
	uint32_t load_milli[3];
	char*filter;
	size_t filter_length;
	size_t filter_capacity;
	system_monitor_identity confirmation_identity;
	system_monitor_sort sort;
	system_monitor_confirmation confirmation;
	char error[SYSTEM_MONITOR_ERROR_MAX];
	bool ascending;
	bool paused;
	bool focused;
	bool filter_active;
	bool dirty;
	bool valid;
};

struct system_monitor_layout{
	gui_rect header;
	gui_rect summary;
	gui_rect toolbar;
	gui_rect filter;
	gui_rect pause_button;
	gui_rect refresh_button;
	gui_rect term_button;
	gui_rect kill_button;
	gui_rect table_header;
	gui_rect table_body;
	gui_rect details;
	gui_rect pid_column;
	gui_rect cpu_column;
	gui_rect memory_column;
	gui_rect state_column;
	gui_rect name_column;
	gui_rect cancel_button;
	gui_rect confirm_button;
	uint32_t row_height;
	bool narrow;
};

struct system_monitor_config{
	const system_monitor_backend_ops*backend;
	void*backend_opaque;
	const gui_window_client_ops*window_ops;
	void*window_opaque;
	unsigned output;
	uint32_t interval_ms;
};

struct system_monitor_accessibility{
	gui_accessibility_node*nodes;
	char(*values)[32];
	char*filter_value;
	char summary[128];
	char details[192];
	gui_accessibility_tree tree;
	size_t capacity;
	size_t filter_value_capacity;
	uint64_t focused_id;
};

struct system_monitor_render_plan{
	bool full;
	bool summary;
	bool toolbar;
	bool table_header;
	bool details;
	bool accessibility;
};

struct system_monitor_app{
	system_monitor_model model;
	gui_window_client window;
	gui_canvas canvas;
	gui_theme theme;
	system_monitor_layout layout;
	uint64_t cookie;
	int64_t touch_start_y;
	int64_t touch_last_y;
	int64_t touch_scroll_remainder;
	gui_scroll_axis_input wheel_input;
	uint32_t pressed_hit;
	uint32_t touch_slot;
	unsigned output;
	bool initialized;
	bool running;
	bool window_alive;
	bool pointer_down;
	bool touch_active;
	bool touch_scroll_candidate;
	bool touch_scrolling;
	bool shift_pressed;
	bool control_pressed;
	bool filter_editing;
	system_monitor_accessibility accessibility;
	system_monitor_render_cache*render_cache;
};

extern const system_monitor_backend_ops system_monitor_proc_backend;

extern int system_monitor_snapshot_reserve(
	system_monitor_snapshot*snapshot,size_t required
);
extern int system_monitor_snapshot_copy(
	system_monitor_snapshot*destination,const system_monitor_snapshot*source
);
extern void system_monitor_snapshot_reset(system_monitor_snapshot*snapshot);
extern void system_monitor_snapshot_destroy(system_monitor_snapshot*snapshot);

extern int system_monitor_model_init(
	system_monitor_model*model,const system_monitor_backend_ops*backend,
	void*opaque,uint32_t interval_ms
);
extern void system_monitor_model_destroy(system_monitor_model*model);
extern int system_monitor_model_refresh(system_monitor_model*model,bool explicit_refresh);
extern int system_monitor_model_set_sort(
	system_monitor_model*model,system_monitor_sort sort
);
extern int system_monitor_model_set_filter(
	system_monitor_model*model,const char*filter
);
extern int system_monitor_model_append_filter(system_monitor_model*model,char value);
extern int system_monitor_model_backspace_filter(system_monitor_model*model);
extern const char*system_monitor_model_filter_text(const system_monitor_model*model);
extern int system_monitor_model_set_visible_rows(
	system_monitor_model*model,size_t rows
);
extern int system_monitor_model_select(
	system_monitor_model*model,size_t view_index
);
extern int system_monitor_model_move_selection(
	system_monitor_model*model,int64_t rows
);
extern int system_monitor_model_scroll(system_monitor_model*model,int64_t rows);
extern const system_monitor_process*system_monitor_model_selected(
	const system_monitor_model*model
);
extern int system_monitor_model_toggle_pause(system_monitor_model*model);
extern int system_monitor_model_request_signal(
	system_monitor_model*model,system_monitor_confirmation confirmation
);
extern int system_monitor_model_confirm_signal(system_monitor_model*model);
extern int system_monitor_model_cancel_signal(system_monitor_model*model);
extern int system_monitor_model_now(
	const system_monitor_model*model,uint64_t*milliseconds
);

extern int system_monitor_layout_compute(
	system_monitor_layout*layout,uint32_t width,uint32_t height,
	const gui_theme*theme
);
extern uint32_t system_monitor_layout_hit(
	const system_monitor_layout*layout,gui_point point
);
extern size_t system_monitor_layout_row(
	const system_monitor_app*app,gui_point point
);
extern int system_monitor_render(system_monitor_app*app);
extern int system_monitor_render_cache_prepare(
	system_monitor_app*app,system_monitor_render_plan*plan
);
extern bool system_monitor_render_cache_row_changed(
	const system_monitor_app*app,size_t row
);
extern int system_monitor_render_cache_capture(system_monitor_app*app);
extern void system_monitor_render_cache_reset(system_monitor_app*app);
extern void system_monitor_render_cache_destroy(system_monitor_app*app);
extern int system_monitor_handle_event(
	system_monitor_app*app,const struct window_event*event
);
extern void system_monitor_input_reset(system_monitor_app*app);
extern bool system_monitor_input_wants_ime(const system_monitor_app*app);
extern int system_monitor_accessibility_init(
	system_monitor_accessibility*accessibility
);
extern void system_monitor_accessibility_destroy(
	system_monitor_accessibility*accessibility
);
extern int system_monitor_accessibility_build(
	system_monitor_accessibility*accessibility,system_monitor_app*app
);
extern int system_monitor_accessibility_publish(
	system_monitor_accessibility*accessibility,system_monitor_app*app
);
extern int system_monitor_accessibility_handle_event(
	system_monitor_accessibility*accessibility,system_monitor_app*app,
	const struct window_event*event
);

extern int system_monitor_app_init(
	system_monitor_app*app,const system_monitor_config*config
);
extern int system_monitor_app_open(system_monitor_app*app);
extern int system_monitor_app_reconfigure(system_monitor_app*app);
extern int system_monitor_app_step(system_monitor_app*app,int timeout_ms);
extern int system_monitor_app_destroy(system_monitor_app*app);

#endif
