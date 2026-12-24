/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_SETTINGS_VIBRATION_H
#define AUXILIARYOS_USER_SETTINGS_VIBRATION_H

#include<stdbool.h>
#include<stdint.h>

#define SETTINGS_VIBRATION_INTENSITY_DEFAULT 60U

extern void settings_vibration_init(void);
extern void settings_vibration_destroy(void);
extern int settings_vibration_refresh(void);
extern int settings_vibration_activate(void);
extern void settings_vibration_suspend(void);
/*
 * A descriptor for poll() that turns readable when anything the getters below
 * report has changed, settings_vibration_scanning() included. Answer it with
 * settings_vibration_poll() and then read the getters again; do not read or
 * close it. It stays the same from settings_vibration_init() until the process
 * ends, and is -1 when the system had none to give.
 */
extern int settings_vibration_fd(void);
/*
 * Makes the descriptor quiet again. 1 when more than the scanning state has
 * changed since the last call, else 0.
 */
extern int settings_vibration_poll(void);
extern bool settings_vibration_available(void);
extern bool settings_vibration_active(void);
extern bool settings_vibration_scanning(void);
extern uint64_t settings_vibration_worker_wakeups(void);
extern int settings_vibration_error(void);
extern int settings_vibration_probe_error(void);
extern int settings_vibration_open_error(void);
extern int settings_vibration_operation_error(void);
extern const char*settings_vibration_device_name(void);
extern unsigned settings_vibration_intensity(void);
extern int settings_vibration_set_intensity(unsigned intensity);
extern int settings_vibration_play_single(void);
extern int settings_vibration_play_pattern(uint64_t now_ms);
extern int settings_vibration_tick(uint64_t now_ms);
extern uint64_t settings_vibration_now_ms(void);
typedef bool(*settings_vibration_foreground_cb)(void);
extern void settings_vibration_set_foreground_check(
	settings_vibration_foreground_cb callback
);
typedef bool(*settings_vibration_intensity_policy)(void*opaque,unsigned intensity);
extern void settings_vibration_set_intensity_policy(
	settings_vibration_intensity_policy policy,void*opaque
);

#endif
