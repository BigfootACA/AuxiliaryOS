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
	bool button_frame_pending;
	bool button_frame_down;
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
/* Route lifecycle policy shared by keyboard escape and evdev reconnect paths. */
extern bool desktop_shell_touchpad_route_preserved(bool configured,bool keep_route);
/* -1: release on WM loss, 1: reacquire after WM return, 0: no action. */
extern int desktop_shell_touchpad_wm_action(
	bool configured,bool wm_up,bool input_open,bool grabbed
);
extern int desktop_shell_touchpad_lock_action(
	bool configured,bool locking,bool input_open,bool grabbed
);
extern bool desktop_shell_touchpad_retry_due(
	bool configured,bool wm_up,bool input_open,bool grabbed,
	uint64_t now,uint64_t retry_after
);
extern bool desktop_shell_touchpad_escape_key(uint16_t code,int32_t value);
extern void desktop_shell_touchpad_event_sent(
	desktop_shell_touchpad*touchpad,const desktop_shell_touchpad_event*event
);
/* Returns 1 when the event belongs to the touchpad stream, 0 otherwise. */
extern int desktop_shell_touchpad_feed(
	desktop_shell_touchpad*touchpad,const struct input_event*input,
	desktop_shell_touchpad_event*events,size_t capacity,size_t*count
);
/* Drives the production WM and lock callbacks with a mocked WM transport. */
#define DESKTOP_SHELL_TOUCHPAD_TEST_UNGRAB_RETRY 0x01U
#define DESKTOP_SHELL_TOUCHPAD_TEST_DISCONNECTED_UNLOCK 0x02U
#define DESKTOP_SHELL_TOUCHPAD_TEST_OTHER 0x04U
#define DESKTOP_SHELL_TOUCHPAD_TEST_SEND_RETRY 0x08U
#define DESKTOP_SHELL_TOUCHPAD_TEST_REOPEN_BACKOFF 0x10U
#define DESKTOP_SHELL_TOUCHPAD_TEST_LOCK_RETRY 0x20U
#define DESKTOP_SHELL_TOUCHPAD_TEST_REOPEN_RELEASE 0x40U
#define DESKTOP_SHELL_TOUCHPAD_TEST_CLEAR_ROUTE 0x80U
#define DESKTOP_SHELL_TOUCHPAD_TEST_RELEASE_BACKOFF 0x100U
#define DESKTOP_SHELL_TOUCHPAD_TEST_IDLE_LOCK 0x200U
#define DESKTOP_SHELL_TOUCHPAD_TEST_LOCK_FAILURE 0x400U
#define DESKTOP_SHELL_TOUCHPAD_TEST_LOCK_LATE 0x800U
#define DESKTOP_SHELL_TOUCHPAD_TEST_LOCK_KEYS 0x1000U
#define DESKTOP_SHELL_TOUCHPAD_TEST_KIOSK 0x2000U
#define DESKTOP_SHELL_TOUCHPAD_TEST_RESTRICTED 0x4000U
#define DESKTOP_SHELL_TOUCHPAD_TEST_LOCK_COMMANDS 0x8000U
#define DESKTOP_SHELL_TOUCHPAD_TEST_KIOSK_LOST 0x10000U
extern unsigned desktop_shell_touchpad_production_selftest(void)__attribute__((weak));

#endif
