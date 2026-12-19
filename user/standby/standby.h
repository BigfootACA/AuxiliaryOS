/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef STANDBY_H
#define STANDBY_H
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/types.h>

#define STANDBY_PATH "/system/standby"
#define STANDBY_INTERVAL_MS 60000
#define STANDBY_WINDOW_MS 10000
#define STANDBY_EXEMPT_MAX 64
#define STANDBY_WAIT_MAX 64
#define STANDBY_WAIT_PER_UID 2
#define STANDBY_WAIT_MS (STANDBY_INTERVAL_MS+5000)

typedef struct{
	bool off;
	uint64_t off_since;
	uid_t exempt[STANDBY_EXEMPT_MAX];
	size_t count;
}standby_policy;

extern void standby_screen(standby_policy*policy,bool off,uint64_t now);
extern int standby_exempt(standby_policy*policy,uid_t uid,bool exempt);
/* Zero permits starting now; otherwise milliseconds until the next window. */
extern int standby_delay(const standby_policy*policy,uid_t uid,uint64_t now);
#endif
