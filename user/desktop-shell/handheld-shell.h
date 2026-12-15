/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_HANDHELD_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_HANDHELD_H

#include<stdbool.h>
#include<stdint.h>

typedef enum desktop_shell_handheld_phase{
	DESKTOP_SHELL_HANDHELD_ACTIVE,
	DESKTOP_SHELL_HANDHELD_PAUSED,
}desktop_shell_handheld_phase;

typedef enum desktop_shell_handheld_action{
	DESKTOP_SHELL_HANDHELD_ACTION_NONE,
	DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_LEFT,
	DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_RIGHT,
	DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_UP,
	DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_DOWN,
	DESKTOP_SHELL_HANDHELD_ACTION_ACTIVATE,
	DESKTOP_SHELL_HANDHELD_ACTION_BACK,
	DESKTOP_SHELL_HANDHELD_ACTION_HOME,
	DESKTOP_SHELL_HANDHELD_ACTION_MENU,
	DESKTOP_SHELL_HANDHELD_ACTION_PAUSE,
	DESKTOP_SHELL_HANDHELD_ACTION_SHOULDER_LEFT,
	DESKTOP_SHELL_HANDHELD_ACTION_SHOULDER_RIGHT,
	DESKTOP_SHELL_HANDHELD_ACTION_TRIGGER_LEFT,
	DESKTOP_SHELL_HANDHELD_ACTION_TRIGGER_RIGHT,
	DESKTOP_SHELL_HANDHELD_ACTION_STICK_LEFT,
	DESKTOP_SHELL_HANDHELD_ACTION_STICK_RIGHT,
	DESKTOP_SHELL_HANDHELD_ACTION_ANALOG,
}desktop_shell_handheld_action;

typedef enum desktop_shell_handheld_profile{
	DESKTOP_SHELL_HANDHELD_PROFILE_POWER_SAVE,
	DESKTOP_SHELL_HANDHELD_PROFILE_BALANCED,
	DESKTOP_SHELL_HANDHELD_PROFILE_PERFORMANCE,
}desktop_shell_handheld_profile;

typedef enum desktop_shell_handheld_route{
	DESKTOP_SHELL_HANDHELD_ROUTE_DROP,
	DESKTOP_SHELL_HANDHELD_ROUTE_SHELL,
	DESKTOP_SHELL_HANDHELD_ROUTE_POINTER,
	DESKTOP_SHELL_HANDHELD_ROUTE_WINDOW,
}desktop_shell_handheld_route;

typedef struct desktop_shell_handheld_event{
	desktop_shell_handheld_action action;
	uint16_t type;
	uint16_t code;
	int32_t value;
	bool pressed;
}desktop_shell_handheld_event;

typedef struct desktop_shell_handheld{
	uint32_t width;
	uint32_t height;
	uint32_t input_generation;
	uint32_t pause_generation;
	uint32_t saved_focus;
	uint32_t saved_view;
	uint32_t gesture_generation;
	uint64_t input_sequence;
	desktop_shell_handheld_phase phase;
	desktop_shell_handheld_profile requested_profile;
	desktop_shell_handheld_profile effective_profile;
	bool touch_secondary;
	bool controller_connected;
}desktop_shell_handheld;

typedef int(*desktop_shell_handheld_pause_fn)(
	void*opaque,uint32_t generation
);
/* Validate a WM pause reply and roll it back if the target was not stopped. */
extern int desktop_shell_handheld_pause_validate(
	int lifecycle_result,bool target_gone,bool paused,int32_t owner_pid,
	bool stopped,uint32_t generation,
	desktop_shell_handheld_pause_fn rollback,void*opaque
);
typedef int(*desktop_shell_handheld_restore_fn)(
	void*opaque,uint32_t generation,uint32_t focus,uint32_t view
);
typedef struct desktop_shell_handheld_focus_wait_ops{
	uint64_t(*now_ms)(void*opaque);
	int(*window_state)(void*opaque,uint32_t id,uint64_t birth,
		bool*found,bool*focused);
	int(*wait_event)(void*opaque,uint64_t timeout_ms);
}desktop_shell_handheld_focus_wait_ops;

extern int desktop_shell_handheld_init(
	desktop_shell_handheld*handheld,uint32_t width,uint32_t height,
	bool gamepad,bool touch_secondary
);
extern bool desktop_shell_handheld_is_fullscreen(
	const desktop_shell_handheld*handheld
);
extern int desktop_shell_handheld_map_input(
	const desktop_shell_handheld*handheld,uint16_t type,uint16_t code,
	int32_t value,desktop_shell_handheld_event*event
);
extern int desktop_shell_handheld_pause(
	desktop_shell_handheld*handheld,
	desktop_shell_handheld_pause_fn pause,void*opaque
);
extern int desktop_shell_handheld_resume(
	desktop_shell_handheld*handheld,
	desktop_shell_handheld_restore_fn restore,void*opaque
);
extern int desktop_shell_handheld_save_context(
	desktop_shell_handheld*handheld,uint32_t focus,uint32_t view
);
extern int desktop_shell_handheld_set_controller(
	desktop_shell_handheld*handheld,bool connected
);
extern int desktop_shell_handheld_wait_focus(
	const desktop_shell_handheld_focus_wait_ops*ops,void*opaque,
	uint32_t id,uint64_t birth,uint64_t timeout_ms
);
/* Reserved shell actions are edge triggered; repeats remain app input. */
extern bool desktop_shell_handheld_is_press_edge(int32_t value);
/* Identify contact events on a touchscreen without claiming side keys. */
extern bool desktop_shell_handheld_is_touch_code(uint16_t type,uint16_t code);
/* Prefer the WM's current modal/focused leaf over a stale task parent. */
extern uint32_t desktop_shell_handheld_input_target(
	uint32_t focused_window,uint32_t fallback_window
);
/* Leave a pause/suspend overlay safely when navigation abandons the task. */
extern int desktop_shell_handheld_cancel_overlay(
	desktop_shell_handheld*handheld
);
extern bool desktop_shell_handheld_shell_gestures_allowed(
	const desktop_shell_handheld*handheld,bool app_focused
);
extern bool desktop_shell_handheld_paused_key_allowed(
	const desktop_shell_handheld*handheld,uint16_t code
);
extern int desktop_shell_handheld_route_input(
	desktop_shell_handheld*handheld,uint16_t type,uint16_t code,int32_t value,
	bool controller,bool touch,bool app_focused,
	desktop_shell_handheld_route*route,desktop_shell_handheld_event*event
);
extern int desktop_shell_handheld_set_profile(
	desktop_shell_handheld*handheld,
	desktop_shell_handheld_profile requested,
	desktop_shell_handheld_profile limit
);

#endif
