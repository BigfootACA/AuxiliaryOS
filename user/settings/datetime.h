/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_SETTINGS_DATETIME_H
#define AUXILIARYOS_USER_SETTINGS_DATETIME_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define SETTINGS_DATETIME_TZ_PATH "/etc/TZ"
#define SETTINGS_DATETIME_ZONE_TEXT_MAX 24U

/* Fixed zones, as minutes east of UTC; libc reads them from /etc/TZ. */
extern size_t settings_datetime_zone_count(void);
extern int32_t settings_datetime_zone_at(size_t index);
/* "UTC+05:30". */
extern void settings_datetime_zone_label(int32_t minutes,char*text,size_t size);
/* The POSIX TZ string for the zone: "<+0530>-5:30", or "UTC0". */
extern int settings_datetime_zone_tz(int32_t minutes,char*text,size_t size);
/* Minutes east of UTC that local time is at now. */
extern int settings_datetime_current_zone(int32_t*minutes);
extern int settings_datetime_set_zone(const char*path,int32_t minutes);
/* Moves the system clock, which the kernel also keeps in the real-time clock. */
extern int settings_datetime_shift(int64_t seconds);

#endif
