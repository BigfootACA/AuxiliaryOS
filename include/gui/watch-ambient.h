/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_WATCH_AMBIENT_H
#define AUXILIARYOS_GUI_WATCH_AMBIENT_H

#include<stdbool.h>
#include<stdint.h>
#include<sys/types.h>

/* Ambient keeps a scene alive with at most one update per second. */
#define GUI_WATCH_AMBIENT_MIN_UPDATE_MS 1000U
#define GUI_WATCH_AMBIENT_DEFAULT_UPDATE_MS 60000U
#define GUI_WATCH_AMBIENT_DEFAULT_MOVEMENT_MS 600000U
#define GUI_WATCH_AMBIENT_DEFAULT_MOVEMENT_STEP 4U
#define GUI_WATCH_AMBIENT_DEFAULT_SAFE_INSET 8U
#define GUI_WATCH_AMBIENT_DEFAULT_BRIGHTNESS 16U
#define GUI_WATCH_AMBIENT_IPC_PATH "/desktop/watch/ambient"
#define GUI_WATCH_AMBIENT_STATE_PROPERTY "State"
#define GUI_WATCH_AMBIENT_EVENTS_CHANNEL "Events"
#define GUI_WATCH_AMBIENT_ENTER_METHOD "Enter"
#define GUI_WATCH_AMBIENT_LEAVE_METHOD "Leave"
#define GUI_WATCH_AMBIENT_WAKE_METHOD "Wake"
#define GUI_WATCH_AMBIENT_SCREEN_OFF_METHOD "ScreenOff"
#define GUI_WATCH_AMBIENT_SCREEN_ON_METHOD "ScreenOn"

typedef struct gui_watch_ambient_policy gui_watch_ambient_policy;
typedef struct gui_watch_ambient_state gui_watch_ambient_state;
typedef struct gui_watch_ambient_event gui_watch_ambient_event;
typedef struct gui_watch_ambient_hooks gui_watch_ambient_hooks;
typedef struct gui_watch_ambient_resources gui_watch_ambient_resources;
typedef struct gui_watch_ambient_ipc gui_watch_ambient_ipc;

typedef enum gui_watch_ambient_input{
	GUI_WATCH_AMBIENT_SIGNAL_SCREEN_OFF,
	GUI_WATCH_AMBIENT_SIGNAL_SCREEN_ON,
	GUI_WATCH_AMBIENT_SIGNAL_TOUCH,
	GUI_WATCH_AMBIENT_SIGNAL_KEY,
	GUI_WATCH_AMBIENT_SIGNAL_NOTIFICATION,
	GUI_WATCH_AMBIENT_SIGNAL_LOCK,
	GUI_WATCH_AMBIENT_SIGNAL_UNLOCK,
	GUI_WATCH_AMBIENT_SIGNAL_ENTER,
	/* Internal owner action used for the authenticated Leave method. */
	GUI_WATCH_AMBIENT_SIGNAL_LEAVE,
}gui_watch_ambient_input;

struct gui_watch_ambient_policy{
	uint32_t width;
	uint32_t height;
	uint32_t scene_width;
	uint32_t scene_height;
	uint32_t update_period_ms;
	uint32_t movement_period_ms;
	uint32_t movement_step_px;
	uint32_t safe_inset_px;
	uint32_t ambient_brightness;
};

struct gui_watch_ambient_event{
	bool update;
	bool moved;
	int32_t x;
	int32_t y;
	uint64_t next_update_ms;
	uint64_t next_movement_ms;
	bool wake;
	bool retired;
	uint64_t generation;
};

struct gui_watch_ambient_resources{
	bool refresh_enabled;
	bool damage_skipped;
	bool timers_paused;
	bool animations_paused;
	bool gpu_held;
	bool input_enabled;
	bool screen_on;
	bool frame_authority;
	bool panel_on;
	uint32_t refresh_period_ms;
	uint32_t brightness;
};

struct gui_watch_ambient_hooks{
	/* A failing setter must leave that resource unchanged. */
	int (*refresh)(void*opaque,bool enabled);
	int (*damage)(void*opaque,bool skipped);
	int (*timers)(void*opaque,bool paused);
	int (*animations)(void*opaque,bool paused);
	int (*gpu)(void*opaque,bool held);
	int (*input)(void*opaque,bool enabled);
	int (*frame_authority)(void*opaque,bool enabled);
	int (*cancel_pending_input)(void*opaque);
	int (*screen)(void*opaque,bool on);
	int (*refresh_period)(void*opaque,uint32_t period_ms);
	int (*get_brightness)(void*opaque,uint32_t*brightness);
	int (*set_brightness)(void*opaque,uint32_t brightness);
	int (*panel_power)(void*opaque,bool on);
	int (*render)(void*opaque,const gui_watch_ambient_event*event,uint32_t background_argb);
	int (*restore_scene)(void*opaque);
};

struct gui_watch_ambient_state{
	gui_watch_ambient_policy policy;
	uint64_t last_ms;
	uint64_t next_update_ms;
	uint64_t next_movement_ms;
	uint32_t phase;
	int32_t x;
	int32_t y;
	uint32_t surface_id;
	uint64_t surface_birth;
	bool initialized;
	bool active;
	bool locked;
	bool suspended;
	bool screen_off;
	bool screen_saved_active;
	bool screen_saved_locked;
	bool have_saved;
	bool have_screen_saved;
	bool owner_bound;
	bool transitioning;
	bool inconsistent;
	bool force_pending;
	uint64_t generation;
	gui_watch_ambient_resources resources;
	gui_watch_ambient_resources saved_resources;
	gui_watch_ambient_resources screen_saved_resources;
	gui_watch_ambient_hooks hooks;
	void*hooks_opaque;
};

/* Initialise a scene. The first tick at now emits its first frame. */
extern int gui_watch_ambient_init(
	gui_watch_ambient_state*state,const gui_watch_ambient_policy*policy,uint64_t now_ms
);
/* Advance the policy; stale clocks fail and due work is coalesced to now. */
extern int gui_watch_ambient_tick(
	gui_watch_ambient_state*state,uint64_t generation,uint64_t now_ms,
	gui_watch_ambient_event*event
);
/* The scene's required background, kept opaque to avoid panel leakage. */
extern uint32_t gui_watch_ambient_background_argb(void);
/* True when a point lies inside the scene's burn-in-safe placement range. */
extern bool gui_watch_ambient_position_valid(
	const gui_watch_ambient_state*state,int32_t x,int32_t y
);
/* Bind the serialized resource authority used by enter/leave and signals. */
extern int gui_watch_ambient_bind(
	gui_watch_ambient_state*state,const gui_watch_ambient_hooks*hooks,void*opaque
);
extern int gui_watch_ambient_unbind(gui_watch_ambient_state*state);
/* Seed the resource snapshot before the first transition. */
extern int gui_watch_ambient_set_resources(
	gui_watch_ambient_state*state,const gui_watch_ambient_resources*resources
);
/* Enter/leave are idempotent and advance the transition generation. */
extern int gui_watch_ambient_enter(gui_watch_ambient_state*state);
extern int gui_watch_ambient_enter_at(gui_watch_ambient_state*state,uint64_t now_ms);
extern int gui_watch_ambient_leave(gui_watch_ambient_state*state,uint64_t generation);
extern int gui_watch_ambient_force_stop(gui_watch_ambient_state*state);
/* Stop ambient while preserving an already-off screen state. */
extern int gui_watch_ambient_stop(gui_watch_ambient_state*state);
/* Serialize screen and wake inputs; stale generations return ESTALE. */
extern int gui_watch_ambient_signal(
	gui_watch_ambient_state*state,gui_watch_ambient_input signal,uint64_t generation,
	gui_watch_ambient_event*event
);
extern uint64_t gui_watch_ambient_generation(const gui_watch_ambient_state*state);
extern bool gui_watch_ambient_active(const gui_watch_ambient_state*state);

/* IPCBUS service: State is a read-only property, methods are actions, Events are hints. */
struct gui_watch_ambient_ipc{
	int bus;
	int state_property;
	int events_channel;
	int enter_method;
	int leave_method;
	int wake_method;
	int screen_off_method;
	int screen_on_method;
	gui_watch_ambient_state*state;
	uid_t authorized_uid;
	void*owner_opaque;
	int (*owner_enter)(void*opaque,uint64_t now_ms);
	int (*owner_action)(void*opaque,gui_watch_ambient_input action,uint64_t generation);
};

extern int gui_watch_ambient_ipc_start(
	gui_watch_ambient_ipc*server,int bus,gui_watch_ambient_state*state,uid_t authorized_uid
);
extern void gui_watch_ambient_ipc_stop(gui_watch_ambient_ipc*server);
extern int gui_watch_ambient_ipc_sync(gui_watch_ambient_ipc*server);
extern int gui_watch_ambient_ipc_bind_owner(
	gui_watch_ambient_ipc*server,void*opaque,
	int (*enter)(void*,uint64_t),
	int (*action)(void*,gui_watch_ambient_input,uint64_t)
);
extern int gui_watch_ambient_ipc_frame(
	gui_watch_ambient_ipc*server,const gui_watch_ambient_event*event
);
extern int gui_watch_ambient_ipc_signal(
	gui_watch_ambient_ipc*server,gui_watch_ambient_input signal,uint64_t generation,
	gui_watch_ambient_event*event
);

#endif
