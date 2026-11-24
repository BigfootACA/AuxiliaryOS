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
extern int settings_vibration_error(void);
extern const char*settings_vibration_device_name(void);
extern unsigned settings_vibration_intensity(void);
extern int settings_vibration_set_intensity(unsigned intensity);
extern int settings_vibration_play_single(void);
extern int settings_vibration_play_pattern(uint64_t now_ms);
extern int settings_vibration_tick(uint64_t now_ms);
extern uint64_t settings_vibration_now_ms(void);

#ifdef SETTINGS_VIBRATION_TEST
extern unsigned settings_vibration_test_session_releases;
extern void settings_vibration_test_fail_watch(int error);
extern void settings_vibration_test_fail_poll(int error);
extern void settings_vibration_test_set_clock(uint64_t now_ms);
extern void settings_vibration_test_clear_clock(void);
#endif

#endif
