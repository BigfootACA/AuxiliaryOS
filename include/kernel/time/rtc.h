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
struct wake_source;

typedef int(*rtc_read_fn)(struct device*dev,struct timespec*time);

typedef struct rtc_alarm{
	struct timespec time;
	bool enabled;
	bool pending;
}rtc_alarm;

typedef struct rtc_alarm_event{
	uint64_t generation;
	rtc_alarm alarm;
	bool valid;
}rtc_alarm_event;

/* Conservative horizons for alarms that repeat by day of month or date. */
#define RTC_ALARM_HORIZON_DAILY   (24U*60U*60U)
#define RTC_ALARM_HORIZON_MONTHLY (28U*24U*60U*60U)
#define RTC_ALARM_HORIZON_YEARLY  (365U*24U*60U*60U)

typedef struct rtc_ops{
	int(*read_time)(struct device*dev,struct timespec*time);
	int(*set_time)(struct device*dev,const struct timespec*time);
	int(*read_alarm)(struct device*dev,rtc_alarm*alarm);
	int(*set_alarm)(struct device*dev,const rtc_alarm*alarm);
	int(*alarm_enable)(struct device*dev,bool enable);
	/* A volatile counter reference can become invalid after registration. */
	bool require_live_time;
	/* Deadlines are aligned to this granularity and kept in absolute range. */
	uint32_t alarm_granularity_sec;
	int64_t alarm_range_min_sec;
	int64_t alarm_range_max_sec;
	/* Maximum seconds ahead of now the hardware can distinguish; 0 is none. */
	uint32_t alarm_horizon_sec;
}rtc_ops;

/* Capabilities of the registered RTC, for object publication. */
typedef struct rtc_info{
	bool present;
	bool can_set_time;
	bool can_read_alarm;
	bool can_set_alarm;
	bool can_toggle_alarm;
	uint32_t alarm_granularity_sec;
	int64_t alarm_range_min_sec;
	int64_t alarm_range_max_sec;
	uint32_t alarm_horizon_sec;
}rtc_info;

extern int rtc_info_get(rtc_info*info);
extern struct device*rtc_device_get(void);
extern int rtc_register(struct device*dev,rtc_read_fn read);
extern int rtc_register_ops(struct device*dev,const rtc_ops*ops);
extern int rtc_unregister(struct device*dev);
extern int rtc_read_time(struct timespec*time);
extern int rtc_set_time(const struct timespec*time);
extern int rtc_read_alarm(rtc_alarm*alarm);
extern int rtc_set_alarm_tagged(const rtc_alarm*alarm,uint64_t generation,
	uint64_t*applied);
extern int rtc_set_alarm(const rtc_alarm*alarm);
extern int rtc_alarm_enable(bool enable);
extern void rtc_alarm_capture(struct device*dev,rtc_alarm_event*event);
extern void rtc_alarm_notify(struct device*dev,const rtc_alarm_event*event);
extern void rtc_alarm_notify_wakeup(struct device*dev,
	const rtc_alarm_event*event,struct wake_source*source,uint64_t ticket);
extern uint64_t rtc_alarm_events(void);
extern void rtc_ipcbus_register(struct device*dev);
extern void rtc_ipcbus_unregister(struct device*dev);
extern void rtc_ipcbus_alarm_notify(struct device*dev,uint64_t generation,
	const struct timespec*deadline);
extern void rtc_ipcbus_alarm_notify_wakeup(struct device*dev,
	uint64_t generation,const struct timespec*deadline,
	struct wake_source*source,uint64_t event);
extern void rtc_ipcbus_time_notify(struct device*dev);
#ifdef CONFIG_SELFTEST
extern int rtc_test_inject_set_time_error(int error);
extern int rtc_test_inject_read_alarm_error(int error);
extern void rtc_alarm_test_set_notify_hook(void(*hook)(void*),void*priv);
extern void rtc_alarm_test_set_locked_hook(void(*hook)(void*),void*priv);
extern bool rtc_test_last_alarm_event(uint64_t*generation,
	bool*have_deadline,struct timespec*deadline);
extern void rtc_test_reset_alarm_calls(void);
extern void rtc_test_alarm_calls(unsigned*enable,unsigned*set);
#endif

#ifdef __cplusplus
}
#endif
#endif
