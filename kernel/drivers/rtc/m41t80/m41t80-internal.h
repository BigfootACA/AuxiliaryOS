/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _RTC_M41T80_INTERNAL_H
#define _RTC_M41T80_INTERNAL_H

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<time.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/connections/i2c.h>
#include<kernel/task/sync.h>
#include<kernel/time/rtc.h>

#define M41T80_REG_SSEC		0x00U
#define M41T80_REG_SEC		0x01U
#define M41T80_REG_MIN		0x02U
#define M41T80_REG_HOUR		0x03U
#define M41T80_REG_WDAY		0x04U
#define M41T80_REG_DAY		0x05U
#define M41T80_REG_MON		0x06U
#define M41T80_REG_YEAR		0x07U
#define M41T80_REG_ALARM_MON	0x0aU
#define M41T80_REG_ALARM_DAY	0x0bU
#define M41T80_REG_ALARM_HOUR	0x0cU
#define M41T80_REG_ALARM_MIN	0x0dU
#define M41T80_REG_ALARM_SEC	0x0eU
#define M41T80_REG_FLAGS	0x0fU

#define M41T80_SEC_ST		BIT(7)
#define M41T80_ALMON_AFE	BIT(7)
#define M41T80_ALMON_SQWE	BIT(6)
#define M41T80_ALHOUR_HT	BIT(6)
#define M41T80_FLAGS_OF		BIT(2)
#define M41T80_FLAGS_AF		BIT(6)
#define M41T80_FEATURE_HT	BIT(0)
#define M41T80_FEATURE_BL	BIT(1)
#define M41T80_FEATURE_SQ	BIT(2)
#define M41T80_FEATURE_WD	BIT(3)
#define M41T80_FEATURE_SQ_ALT	BIT(4)

typedef struct m41t80_calendar{
	unsigned year;
	unsigned month;
	unsigned day;
	unsigned hour;
	unsigned minute;
	unsigned second;
	unsigned wday;
}m41t80_calendar;

typedef struct m41t80{
	i2c_client*client;
	device rtc_dev;
	rtc_ops rtc_ops;
	mutex op_lock;
	uint32_t features;
	bool rtc_registered;
}m41t80;

extern int m41t80_probe(i2c_client*client,const i2c_device_id*id);
extern int m41t80_remove(i2c_client*client);

#endif
