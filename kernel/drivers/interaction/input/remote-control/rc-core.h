/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Raw infrared transmit device interface, modelled after Linux rc-core. */

#ifndef KERNEL_DRIVERS_INTERACTION_INPUT_REMOTE_CONTROL_RC_CORE_H
#define KERNEL_DRIVERS_INTERACTION_INPUT_REMOTE_CONTROL_RC_CORE_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>

typedef struct rc_dev rc_dev;
typedef struct device device;

struct rc_dev{
	device*dev;
	const char*device_name;
	const char*driver_name;
	void*priv;
	/* Callbacks return zero on success or a positive errno. */
	int(*tx_ir)(rc_dev*rc,const uint32_t*durations,size_t count);
	int(*set_tx_carrier)(rc_dev*rc,uint32_t carrier_hz);
	int(*set_tx_duty_cycle)(rc_dev*rc,uint32_t duty_percent);
	int(*set_tx_mask)(rc_dev*rc,uint32_t mask);
	mutex lock;
	char cdev_name[32];
	unsigned index;
	unsigned open_count;
	bool registered;
	bool published;
};

extern int rc_register_device(rc_dev*rc);
extern int rc_unregister_device(rc_dev*rc);

#endif
