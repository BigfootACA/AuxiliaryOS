/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_NET_PHY_SFP_INTERNAL_H
#define _KERNEL_DRIVERS_NET_PHY_SFP_INTERNAL_H

#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/atomic.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/i2c.h>
#include<kernel/net/sfp.h>

struct sfp_bus{
	spinlock lock;
	mutex callback_lock;
	mutex lifecycle_lock;
	device*dev;
	i2c_adapter*i2c;
	gpio_desc*moddef;
	gpio_desc*los;
	gpio_desc*tx_fault;
	gpio_desc*tx_disable;
	gpio_desc*rate_select[2];
	task*worker;
	wait_queue wait;
	atomic_t refs;
	const sfp_upstream_ops*ops;
	void*upstream;
	task*callback_task;
	sfp_module_info module;
	sfp_bus*next;
	unsigned callbacks;
	unsigned eeprom_retry;
	bool present;
	bool module_valid;
	bool started;
	bool link;
	bool registered;
	bool stopping;
	bool removed;
};

extern spinlock sfp_lock;
extern sfp_bus*sfp_buses;
extern bool sfp_link_callback_begin(sfp_bus*bus,bool link,const sfp_upstream_ops**ops,void**upstream);
extern void sfp_callback_end(sfp_bus*bus);
extern void sfp_wait_callbacks(sfp_bus*bus);
extern int sfp_gpio_input(device*dev,const char*name,gpio_desc**out);
extern int sfp_gpio_output(device*dev,const char*name,bool value,gpio_desc**out);
extern i2c_adapter*sfp_find_i2c(of_node*node);
extern void sfp_set_tx_disable(sfp_bus*bus,bool disable);
extern int sfp_monitor(void*arg);

#endif
