/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_RTC_H
#define _KERNEL_RTC_H
#ifdef __cplusplus
extern "C"{
#endif

struct device;
struct timespec;

typedef int(*rtc_read_fn)(struct device*dev,struct timespec*time);

extern int rtc_register(struct device*dev,rtc_read_fn read);
extern int rtc_read_time(struct timespec*time);

#ifdef __cplusplus
}
#endif
#endif
