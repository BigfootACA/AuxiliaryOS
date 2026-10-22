/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _HYM8563_INTERNAL_H
#define _HYM8563_INTERNAL_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/i2c.h>
#include<kernel/core/irq.h>
#include<kernel/core/irq-thread.h>
#include<kernel/time/rtc.h>
#include<kernel/soc/clock.h>

#define HYM8563_CTL1              0x00U
#define HYM8563_CTL1_STOP         BIT(5)
#define HYM8563_CTL2              0x01U
#define HYM8563_CTL2_TI_TP        BIT(4)
#define HYM8563_CTL2_AF           BIT(3)
#define HYM8563_CTL2_TF           BIT(2)
#define HYM8563_CTL2_AIE          BIT(1)
#define HYM8563_CTL2_TIE          BIT(0)
#define HYM8563_SEC               0x02U
#define HYM8563_SEC_VL            BIT(7)
#define HYM8563_MIN               0x03U
#define HYM8563_HOUR              0x04U
#define HYM8563_DAY               0x05U
#define HYM8563_WEEKDAY           0x06U
#define HYM8563_MONTH             0x07U
#define HYM8563_YEAR              0x08U
#define HYM8563_ALM_MIN           0x09U
#define HYM8563_ALM_DISABLE       BIT(7)
#define HYM8563_CLKOUT            0x0dU
#define HYM8563_CLKOUT_ENABLE     BIT(7)
#define HYM8563_CLKOUT_MASK       0x03U

typedef struct hym_calendar{
	unsigned year;
	unsigned month;
	unsigned day;
	unsigned hour;
	unsigned minute;
	unsigned second;
	unsigned wday;
}hym_calendar;

typedef struct hym8563{
	i2c_client*client;
	device rtc_dev;
	clk_hw clkout;
	clk_hw*clocks[1];
	clk_provider provider;
	char clock_name[64];
	mutex op_lock;
	// the alarm interrupt, read and cleared over I2C in a thread of its own
	irq_thread*irq_thread;
	unsigned irq;
	bool clock_registered;
	bool provider_registered;
}hym8563;

extern const rtc_ops hym_rtc_ops;
extern const clk_ops hym_clk_ops;
extern int hym_start_irq(hym8563*hym);
extern void hym_stop_irq(hym8563*hym);

#endif
