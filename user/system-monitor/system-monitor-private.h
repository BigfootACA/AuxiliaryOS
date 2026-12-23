/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_SYSTEM_MONITOR_PRIVATE_H
#define AUXILIARYOS_USER_SYSTEM_MONITOR_PRIVATE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/types.h>
#include<lvgl.h>
#include<sys/window.h>

#define SYSTEM_MONITOR_STORAGE_INITIAL_CAPACITY 64U
#define SYSTEM_MONITOR_NAME_MAX 64U
#define SYSTEM_MONITOR_COMMAND_MAX 192U
#define SYSTEM_MONITOR_ERROR_MAX 128U
#define SYSTEM_MONITOR_DEFAULT_INTERVAL_MS 1000U
#define SYSTEM_MONITOR_MIN_INTERVAL_MS 100U
#define SYSTEM_MONITOR_MAX_INTERVAL_MS 60000U
#define SYSTEM_MONITOR_NO_INDEX SIZE_MAX

typedef enum system_monitor_sort system_monitor_sort;
typedef enum system_monitor_confirmation system_monitor_confirmation;
typedef struct system_monitor_identity system_monitor_identity;
typedef struct system_monitor_process system_monitor_process;
typedef struct system_monitor_snapshot system_monitor_snapshot;
typedef struct system_monitor_backend_ops system_monitor_backend_ops;
typedef struct system_monitor_history system_monitor_history;
typedef struct system_monitor_model system_monitor_model;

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
	void(*command)(void*opaque,system_monitor_process*process);
	int(*identity)(void*opaque,pid_t pid,system_monitor_identity*identity);
	/* Signals that very process; EAGAIN when its pid now names another one. */
	int(*send_signal)(void*opaque,const system_monitor_identity*identity,int signal_number);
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
extern const char*system_monitor_model_selected_command(system_monitor_model*model);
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

/* The window's model, for main to fill before the window opens. */
extern system_monitor_model*sysmon_model(void);
/* An aux_lv_app_build_fn and aux_lv_app_event_fn for the window. */
extern void sysmon_build(lv_obj_t*screen,void*opaque);
extern int sysmon_event(const struct window_event*event,void*opaque);
/* Draws what the model holds now, rather than once LVGL runs its timers. */
extern void sysmon_sync_now(void);
/* Stops the refresh timer and forgets the window's objects, before the model goes. */
extern void sysmon_teardown(void);

#endif
