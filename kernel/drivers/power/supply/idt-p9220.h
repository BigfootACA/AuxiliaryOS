/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_IDT_P9220_H
#define KERNEL_IDT_P9220_H
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/connections/i2c.h>
#include<kernel/task/workqueue.h>
#include<kernel/power/power_supply.h>

typedef struct p9220_sample{
	int online,health,status,voltage_uv,current_ua;
}p9220_sample;

typedef struct p9220{
	i2c_device bus;
	power_supply*psy;
	power_supply_desc desc;
	mutex lock;
	delayed_work poll;
	p9220_sample last;
	bool stopping;
}p9220;

extern const power_supply_desc p9220_supply_desc;
extern void p9220_poll(work_struct*work);
#endif
