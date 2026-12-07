/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_SETTINGS_BACKLIGHT_H
#define AUXILIARYOS_USER_SETTINGS_BACKLIGHT_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define SETTINGS_BACKLIGHT_SYSFS "/sys/class/backlight"

/*
 * Writes percentage (1..100) to the first backlight device found under base
 * (NULL/empty uses /sys/class/backlight), scaled by its max_brightness.
 * Returns 0 on success, -1 with errno when no device exists or a write fails.
 */
extern int settings_backlight_apply(const char*base,uint32_t percentage);
/* Apply or read the active display output's panel brightness through IPCBUS. */
extern int settings_backlight_apply_output(unsigned output,uint32_t percentage);
extern int settings_backlight_read_output(unsigned output,uint32_t*percentage);
/* Human-readable label for the home row, e.g. "80%". */
extern void settings_backlight_label(uint32_t percentage,char*text,size_t size);

#endif
