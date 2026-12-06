/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_TOUCHPAD_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_TOUCHPAD_H

#include <linux/input.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DESKTOP_SHELL_TOUCHPAD_MAX_EVENTS 4U

typedef struct desktop_shell_touchpad_event{
	uint16_t type;
	uint16_t code;
	int32_t value;
}desktop_shell_touchpad_event;

typedef struct desktop_shell_touchpad{
	int32_t x;
	int32_t y;
	int64_t dx;
	int64_t dy;
	uint32_t slot;
	bool enabled;
	bool contact;
	bool moved;
	bool tap_pending;
	bool have_x;
	bool have_y;
	bool button_down;
	bool button_pending;
}desktop_shell_touchpad;

extern void desktop_shell_touchpad_init(desktop_shell_touchpad*touchpad);
extern int desktop_shell_touchpad_set_enabled(
	desktop_shell_touchpad*touchpad,bool enabled
);
extern int desktop_shell_touchpad_release(
	desktop_shell_touchpad*touchpad,
	desktop_shell_touchpad_event*events,size_t capacity,size_t*count
);
extern bool desktop_shell_touchpad_enabled(
	const desktop_shell_touchpad*touchpad
);
/* Returns 1 when the event belongs to the touchpad stream, 0 otherwise. */
extern int desktop_shell_touchpad_feed(
	desktop_shell_touchpad*touchpad,const struct input_event*input,
	desktop_shell_touchpad_event*events,size_t capacity,size_t*count
);

#endif
