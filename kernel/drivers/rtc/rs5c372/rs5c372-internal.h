/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _RTC_RS5C372_INTERNAL_H
#define _RTC_RS5C372_INTERNAL_H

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

#define RS5C372_REG_SECS	0U
#define RS5C372_REG_MINS	1U
#define RS5C372_REG_HOURS	2U
#define RS5C372_REG_WDAY	3U
#define RS5C372_REG_DAY		4U
#define RS5C372_REG_MONTH	5U
#define RS5C372_REG_YEAR	6U
#define RS5C_REG_ALARM_A_MIN	8U
#define RS5C_REG_ALARM_A_HOURS	9U
#define RS5C_REG_ALARM_A_WDAY	10U
#define RS5C_REG_CTRL1		14U
#define RS5C_REG_CTRL2		15U
#define RS5C372A_CTRL1_SL1	BIT(5)
#define RV5C387_CTRL1_24	BIT(5)
#define RS5C372_CTRL2_24	BIT(5)
#define RS5C_CTRL1_AALE	BIT(7)
#define RS5C_CTRL2_XSTP	BIT(4)
#define RS5C_CTRL2_AAFG	BIT(1)
#define RS5C_ADDR(_reg)		((uint8_t)((_reg)<<4))

typedef enum rs5c372_type{
	RS5C_R2025SD,
	RS5C_R2221TL,
	RS5C_RS5C372A,
	RS5C_RS5C372B,
	RS5C_RV5C386,
	RS5C_RV5C387A,
}rs5c372_type;

typedef struct rs5c372_calendar{
	unsigned year;
	unsigned month;
	unsigned day;
	unsigned hour;
	unsigned minute;
	unsigned second;
	unsigned wday;
}rs5c372_calendar;

typedef struct rs5c372{
	i2c_client*client;
	device rtc_dev;
	rtc_ops rtc_ops;
	mutex op_lock;
	rs5c372_type type;
	uint8_t regs[16];
	bool time24;
	bool rtc_registered;
}rs5c372;

extern int rs5c372_probe(i2c_client*client,const i2c_device_id*id);
extern int rs5c372_remove(i2c_client*client);

#endif
