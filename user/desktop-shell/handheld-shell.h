/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_HANDHELD_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_HANDHELD_H

#include<stdbool.h>
#include<stdint.h>

typedef enum desktop_shell_handheld_phase{
	DESKTOP_SHELL_HANDHELD_ACTIVE,
	DESKTOP_SHELL_HANDHELD_PAUSED,
	DESKTOP_SHELL_HANDHELD_SUSPENDED,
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
	DESKTOP_SHELL_HANDHELD_ACTION_SUSPEND,
	DESKTOP_SHELL_HANDHELD_ACTION_ANALOG,
}desktop_shell_handheld_action;

typedef enum desktop_shell_handheld_profile{
	DESKTOP_SHELL_HANDHELD_PROFILE_POWER_SAVE,
	DESKTOP_SHELL_HANDHELD_PROFILE_BALANCED,
	DESKTOP_SHELL_HANDHELD_PROFILE_PERFORMANCE,
}desktop_shell_handheld_profile;

typedef struct desktop_shell_handheld_event{
	desktop_shell_handheld_action action;
	int32_t value;
	bool pressed;
}desktop_shell_handheld_event;

typedef struct desktop_shell_handheld{
	uint32_t width;
	uint32_t height;
	uint32_t input_generation;
	uint32_t checkpoint_generation;
	desktop_shell_handheld_phase phase;
	desktop_shell_handheld_profile requested_profile;
	desktop_shell_handheld_profile effective_profile;
	bool touch_secondary;
}desktop_shell_handheld;

typedef int(*desktop_shell_handheld_checkpoint_fn)(
	void*opaque,uint32_t generation
);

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
	desktop_shell_handheld_checkpoint_fn checkpoint,void*opaque
);
extern int desktop_shell_handheld_suspend(
	desktop_shell_handheld*handheld,
	desktop_shell_handheld_checkpoint_fn checkpoint,void*opaque
);
extern int desktop_shell_handheld_resume(desktop_shell_handheld*handheld);
extern int desktop_shell_handheld_set_profile(
	desktop_shell_handheld*handheld,
	desktop_shell_handheld_profile requested,
	desktop_shell_handheld_profile limit
);

#endif
