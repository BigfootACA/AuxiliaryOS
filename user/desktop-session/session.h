/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SESSION_H
#define AUXILIARYOS_USER_DESKTOP_SESSION_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<ipcbus.h>
#include"multimon.h"
#include<sys/types.h>
#include<gui/wm-protocol.h>

/* The unit the shell runs as, which the session's unit file lists in AUX_WM_INPUT_CALLERS. */
#define DESKTOP_SESSION_SHELL_UNIT "desktop-session"
#define DESKTOP_SESSION_DISPLAY_TEXT_MAX 16U
#define DESKTOP_SESSION_DISPLAY_KEY_MAX DESKTOP_MULTIMON_DISPLAY_KEY_MAX
#define DESKTOP_SESSION_WM_PATH_MAX 64U
#define DESKTOP_SESSION_RESTART_LIMIT 3U
#define DESKTOP_SESSION_RESTART_WINDOW_MS 10000U
#define DESKTOP_SESSION_RESTART_BASE_MS 100U
#define DESKTOP_SESSION_RESTART_MAX_DELAY_MS 2000U
#define DESKTOP_SESSION_POLL_MS 50U
#define DESKTOP_SESSION_STOP_GRACE_MS 1000U
#define DESKTOP_SESSION_BOOTMENU_APP "/usr/share/auxiliaryos/apps/bootmenu.desktop"
/* How long the rest wait for imaged to serve before starting without it. */
#define DESKTOP_SESSION_IMAGES_WAIT_MS 3000U
/*
 * How long what shows a window waits for its display's manager to hold the
 * output: the most that manager spends taking it, then a little for it to
 * start and say so. It has given up, and exited, by then; a wait over cannot
 * leave clients to start while it is still claiming.
 */
#define DESKTOP_SESSION_WM_WAIT_MS (WM_OPEN_BUDGET_MS+2000U)
#define DESKTOP_SESSION_KIOSK_PATH_MAX 256U
#define DESKTOP_SESSION_BOOTMENU_ID_MAX 256U

typedef struct desktop_session_options desktop_session_options;
typedef struct desktop_session_process_ops desktop_session_process_ops;
typedef struct desktop_session_clock_ops desktop_session_clock_ops;
typedef struct desktop_session_output_ops desktop_session_output_ops;
typedef struct desktop_session_display desktop_session_display;
typedef struct desktop_session_output desktop_session_output;
typedef struct desktop_session_input desktop_session_input;
typedef struct desktop_session_service desktop_session_service;
typedef struct desktop_session desktop_session;

typedef struct desktop_session_owner_watch{
	uint32_t window;
	uint64_t owner_bus;
	int handle;
	char path[DESKTOP_SESSION_WM_PATH_MAX];
	char name[32];
}desktop_session_owner_watch;

enum desktop_session_service_id{
	DESKTOP_SESSION_SERVICE_WINDOW_MANAGER,
	DESKTOP_SESSION_SERVICE_NOTIFICATIONS,
	DESKTOP_SESSION_SERVICE_ASSISTIVE,
	DESKTOP_SESSION_SERVICE_SHELL,
	/* One imaged for the whole session; it decodes and caches every image drawn. */
	DESKTOP_SESSION_SERVICE_IMAGES,
	/* Runs once before the shells start; they wait until it has exited. */
	DESKTOP_SESSION_SERVICE_BOOTMENU,
	DESKTOP_SESSION_SERVICE_TYPE_COUNT,
};

static inline bool desktop_session_service_is_accessibility(
	enum desktop_session_service_id service_id
){
	return service_id==DESKTOP_SESSION_SERVICE_ASSISTIVE;
}

struct desktop_session_display{
	char text[DESKTOP_SESSION_DISPLAY_TEXT_MAX];
	char key[DESKTOP_SESSION_DISPLAY_KEY_MAX];
	const char*mode;
	/* The explicit connector policy, kept separate from the resolved mode. */
	const char*selection;
	unsigned id;
	/* The output's generation, which a new mode or rotation advances. */
	uint64_t generation;
	bool generation_known;
	unsigned transport_index;
	uint64_t attach_generation;
	/* The kernel's number for this registration: a mode keeps it, a replug does not. */
	uint64_t attachment;
	/* Degrees, as listed with the size: a half turn changes nothing else. */
	uint32_t rotation;
	desktop_multimon_rect geometry;
	desktop_multimon_rect workarea;
	uint32_t logical_dpi;
	uint32_t physical_dpi;
	uint32_t ui_scale_milli;
	uint32_t font_scale_milli;
	bool present;
	/* Its services restart once to lay out a new size, rotation or attachment. */
	bool relayout;
};

struct desktop_session_output{
	char key[DESKTOP_SESSION_DISPLAY_KEY_MAX];
	unsigned transport_index;
	uint64_t attach_generation;
	uint64_t attachment;
	uint32_t rotation;
	desktop_multimon_rect geometry;
	desktop_multimon_rect workarea;
	uint32_t logical_dpi;
	uint32_t physical_dpi;
	uint32_t ui_scale_milli;
	uint32_t font_scale_milli;
	uint32_t workspace_count;
	bool present;
	bool touch;
	bool keyboard;
};

struct desktop_session_input{
	char*path;
	unsigned display_id;
	bool display_bound;
};

struct desktop_session_options{
	desktop_session_display*displays;
	desktop_session_input*inputs;
	char mode[16];
	char watch_shape[8];
	char watch_input[8];
	bool mode_explicit;
	bool watch_shape_explicit;
	bool watch_input_explicit;
	char theme[24];
	char nav[16];
	char dpi[8];
	char cutout[64];
	char hinge[16],hinge_gap[16];
	char kiosk[DESKTOP_SESSION_KIOSK_PATH_MAX];
	char bootmenu_default[DESKTOP_SESSION_BOOTMENU_ID_MAX];
	char bootmenu_timeout[16];
	unsigned hinge_display;
	size_t display_count;
	size_t display_capacity;
	size_t input_count;
	size_t input_capacity;
	pid_t supervisor_pid;
	bool once;
	bool no_notifications;
	bool no_assistive;
	bool no_images;
	bool exercise_handheld;
	bool bootmenu;
	/* Explicitly route the primary phone touch surface to this output. */
	unsigned touchpad_output;
	bool touchpad_output_set;
	bool exercise_launcher;
};

struct desktop_session_process_ops{
	/*
	 * The manager-owned path is used when available; tests may use spawn.
	 * args are the component's options after its program and display.
	 */
	pid_t(*spawn_delegated)(
		void*opaque,const char*role,const char*display,
		char*const args[],uint64_t*handle
	);
	pid_t(*spawn)(
		void*opaque,const char*path,char*const argv[],
		enum desktop_session_service_id service_id
	);
	pid_t(*wait)(void*opaque,pid_t pid,int*status,int options);
	int(*signal_group)(void*opaque,pid_t leader,int signal_number);
	int(*signal_delegated)(void*opaque,uint64_t handle,int signal_number);
	/* Whether a started service serves yet; NULL takes every one as ready once started. */
	bool(*ready)(void*opaque,enum desktop_session_service_id id);
	/*
	 * Whether the manager serving wm_path, the process pid, holds its output;
	 * what another process made of it does not count. NULL takes it as held
	 * once started.
	 */
	bool(*wm_ready)(void*opaque,const char*wm_path,pid_t pid);
	int(*authorize_shell)(void*opaque,const char*path,pid_t shell);
	int(*authorize_touchpad)(void*opaque,const char*path,pid_t shell);
};

unsigned desktop_session_display_transport(const desktop_session_display*display);
int desktop_session_launch_path(char*path,size_t capacity,unsigned transport_index);
int desktop_session_set_output_mode(
	desktop_session_options*options,const desktop_session_output_ops*ops,
	void*opaque,unsigned display,const char*mode
);

typedef struct desktop_session_launch_context{
	char display[24];
	unsigned id;
	int method;
}desktop_session_launch_context;

/* One LaunchApp method per present display, at the path of its transport index. */
extern int desktop_session_publish_launch_methods(
	int bus,const desktop_session_display*displays,size_t count,ipcbus_method_cb handler
);
extern void desktop_session_launch_contexts_close(void);

struct desktop_session_clock_ops{
	int(*now_ms)(void*opaque,uint64_t*value);
	int(*sleep_ms)(void*opaque,unsigned milliseconds);
};

struct desktop_session_output_ops{
	/* The window outputs there are, the first capacity into outputs: how many, or -1 and errno. */
	int(*list)(void*opaque,unsigned*outputs,size_t capacity);
	/* As list, also giving each output's generation, UINT64_MAX when unknown; optional. */
	int(*list_generations)(void*opaque,unsigned*outputs,uint64_t*generations,size_t capacity);
	/* Stable connector/EDID snapshots.  list remains for old test providers. */
	int(*snapshot)(void*opaque,desktop_session_output*outputs,size_t capacity);
	/* Read an output's persisted mode; AUTO means no saved override. */
	int(*load)(void*opaque,const char*key,shell_prefs_mode*mode);
	/* Atomically persist an output's mode; NULL means no persistent store. */
	int(*store)(void*opaque,const char*key,shell_prefs_mode mode);
};

/* How often a manager that does not answer is asked, the wait doubling from 500 ms: the last
 * after 15.5 s, while the shell still tries to attach. */
#define DESKTOP_SESSION_AUTHORIZE_ATTEMPTS 6U

/* A manager's leave for one shell. */
typedef struct desktop_session_grant{
	pid_t authorized,asked;
	uint64_t after;
	unsigned failures;
	bool stopped;
}desktop_session_grant;

struct desktop_session_service{
	const char*name;
	const char*path;
	enum desktop_session_service_id id;
	size_t display_index;
	/* where the display's window manager serves on the bus */
	char wm_path[DESKTOP_SESSION_WM_PATH_MAX];
	/* Storage for the shell's explicit external touchpad WM argument. */
	char touchpad_wm_path[DESKTOP_SESSION_WM_PATH_MAX];
	pid_t pid;
	desktop_session_grant shell_grant;
	desktop_session_grant touchpad_grant;
	uint64_t handle;
	bool delegated;
	uint64_t spawned_at;
	uint64_t restart_window_start;
	uint64_t next_restart;
	uint64_t retire_deadline;
	unsigned restart_count;
	int last_status;
	bool enabled;
	bool running;
	bool failed;
	/* It has served once: what waits for it goes ahead from then on. */
	bool ready;
	bool retired;
};

struct desktop_session{
	const desktop_session_options*options;
	const desktop_session_process_ops*process;
	const desktop_session_clock_ops*clock;
	void*backend_opaque;
	desktop_session_service*services;
	char supervisor_pid[24];
	size_t service_count;
	size_t service_capacity;
	size_t display_count;
	uint64_t stop_deadline;
	int stop_signal;
	int result;
	bool stopping;
	bool started;
	bool finished;
	/* The boot menu chose the desktop: shells start under it, which goes once one shows. */
	bool menu_continued;
	bool window_validation_backend;
	desktop_multimon multimon;
	desktop_session_owner_watch owner_watches[DESKTOP_MULTIMON_MAX_WINDOWS];
	size_t owner_watch_count;
};

extern void desktop_session_options_init(desktop_session_options*options);
extern void desktop_session_options_destroy(desktop_session_options*options);
extern int desktop_session_options_parse(
	int argc,char**argv,desktop_session_options*options
);
extern void desktop_session_options_usage(const char*name);
extern int desktop_session_display_add(
	desktop_session_options*options,const char*text,unsigned display
);
extern int desktop_session_output_key(
	char*key,size_t capacity,const char*connector,int64_t edid
);
/*
 * Whether the manager at wm_path, the process pid, published on bus that it
 * holds its output: an object some other process made there, or an earlier
 * manager left, says nothing of this one. True without a path that fits to ask.
 */
extern bool desktop_session_wm_ready_on_bus(int bus,const char*wm_path,pid_t pid);
/* Every output the kernel lists at /kernel/window, unless the options name some; ops NULL for the bus. */
extern int desktop_session_discover_displays(
	desktop_session_options*options,
	const desktop_session_output_ops*ops,void*opaque
);
extern int desktop_session_refresh_displays(
	desktop_session_options*options,
	const desktop_session_output_ops*ops,void*opaque
);

extern int desktop_session_init(
	desktop_session*session,const desktop_session_options*options,
	const desktop_session_process_ops*process,
	const desktop_session_clock_ops*clock,void*opaque
);
extern void desktop_session_destroy(desktop_session*session);
extern int desktop_session_start(desktop_session*session);
extern int desktop_session_update_displays(desktop_session*session);
extern int desktop_session_sync_multimon(desktop_session*session);
extern int desktop_session_publish_multimon(desktop_session*session);
extern int desktop_session_validate_window(
	desktop_session*session,uint32_t display,uint32_t handle,pid_t owner_tgid
);
extern int desktop_session_validate_window_lease(
	desktop_session*session,uint32_t display,uint32_t handle,pid_t owner_tgid,
	char*lease_name,size_t lease_capacity
);
extern size_t desktop_session_release_disconnected_windows(desktop_session*session);
extern void desktop_session_owner_watches_destroy(desktop_session*session);
extern int desktop_session_reap(desktop_session*session);
extern int desktop_session_delegated_exit(
	desktop_session*session,uint64_t handle,int status
);
/* A lost delegated event stream stops all delegated services fail-closed. */
extern int desktop_session_delegated_lost(desktop_session*session);
extern int desktop_session_step(desktop_session*session);
extern void desktop_session_request_stop(desktop_session*session,int signal_number);
extern void desktop_session_continue_menu(desktop_session *session);
extern void desktop_session_check_bootmenu(desktop_session_options*options,const char*path);
extern int desktop_session_shutdown(desktop_session*session);
extern bool desktop_session_running(const desktop_session*session);

#endif
