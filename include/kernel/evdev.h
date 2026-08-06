/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_EVDEV_H
#define _KERNEL_EVDEV_H
#include<stdint.h>

/* Linux input-event ABI (time is kept in microseconds for compatibility). */
typedef struct evdev_event evdev_event;
typedef struct evdev_id evdev_id;
struct evdev_id{uint16_t bustype,vendor,product,version;};
struct evdev_event{
	int64_t tv_sec;
	int64_t tv_usec;
	uint16_t type;
	uint16_t code;
	int32_t value;
};
#define EV_VERSION 0x010001
#define EVIOCGVERSION 0x80044501UL
#define EVIOCGID      0x80084502UL
#define EVIOCGNAME(len) (0x80004506UL|((unsigned long)(len)<<16))
#define EVIOCGRAB    0x40044590UL

int evdev_init(void);

#endif
