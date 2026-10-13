/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_RTC_H
#define _KERNEL_RTC_H
#include<stdint.h>
#include<stdbool.h>
#include<time.h>
#ifdef __cplusplus
extern "C"{
#endif

struct device;

typedef int(*rtc_read_fn)(struct device*dev,struct timespec*time);

typedef struct rtc_alarm{
	struct timespec time;
	bool enabled;
	bool pending;
}rtc_alarm;

typedef struct rtc_ops{
	int(*read_time)(struct device*dev,struct timespec*time);
	int(*set_time)(struct device*dev,const struct timespec*time);
	int(*read_alarm)(struct device*dev,rtc_alarm*alarm);
	int(*set_alarm)(struct device*dev,const rtc_alarm*alarm);
	int(*alarm_enable)(struct device*dev,bool enable);
}rtc_ops;

extern int rtc_register(struct device*dev,rtc_read_fn read);
extern int rtc_register_ops(struct device*dev,const rtc_ops*ops);
extern int rtc_unregister(struct device*dev);
extern int rtc_read_time(struct timespec*time);
extern int rtc_set_time(const struct timespec*time);
extern int rtc_read_alarm(rtc_alarm*alarm);
extern int rtc_set_alarm(const rtc_alarm*alarm);
extern int rtc_alarm_enable(bool enable);
extern void rtc_alarm_notify(struct device*dev);
extern uint64_t rtc_alarm_events(void);

#ifdef __cplusplus
}
#endif
#endif
