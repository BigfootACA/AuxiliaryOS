/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_POWER_PWRSEQ_H
#define _KERNEL_POWER_PWRSEQ_H
#include<kernel/core/driver.h>

struct pwrseq_device;
struct pwrseq_desc;
typedef int(*pwrseq_power_state_func)(struct pwrseq_device*pwrseq);

struct pwrseq_unit_data{
	const char*name;
	const struct pwrseq_unit_data*const*deps;
	pwrseq_power_state_func enable;
	pwrseq_power_state_func disable;
};

struct pwrseq_target_data{
	const char*name;
	const struct pwrseq_unit_data*unit;
	pwrseq_power_state_func post_enable;
};

struct pwrseq_config{
	device*parent;
	void*drvdata;
	int(*match)(struct pwrseq_device*pwrseq,device*consumer);
	const struct pwrseq_target_data*const*targets;
};

enum{
	PWRSEQ_STATE_UNKNOWN,
	PWRSEQ_STATE_ON,
	PWRSEQ_STATE_OFF,
};

extern struct pwrseq_device*pwrseq_device_register(const struct pwrseq_config*config);
extern int pwrseq_device_unregister(struct pwrseq_device*pwrseq);
extern void*pwrseq_device_get_drvdata(struct pwrseq_device*pwrseq);
extern struct pwrseq_desc*pwrseq_get(device*dev,const char*target);
/* Failed disable retains the descriptor and all unfinished dependencies. */
extern int pwrseq_put(struct pwrseq_desc*desc);
extern int pwrseq_enable(struct pwrseq_desc*desc);
extern int pwrseq_disable(struct pwrseq_desc*desc);
extern int pwrseq_get_state(struct pwrseq_desc*desc);
extern device*pwrseq_to_device(struct pwrseq_desc*desc);
#endif
