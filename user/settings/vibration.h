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
