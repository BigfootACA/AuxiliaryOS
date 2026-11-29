/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_USB_TYPEC_CORE_H
#define KERNEL_DRIVERS_USB_TYPEC_CORE_H

#include<defines.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/task/sync.h>
#include<kernel/usb/typec.h>

#define TYPEC_MAX_CONNECTIONS 8U

struct typec_switch_dev{
	device*provider;
	fdt tree;
	int node;
	const char*name;
	typec_switch_set_fn set;
	typec_switch_set_port_fn set_port;
	void*driver_data;
	mutex lock;
	typec_switch_dev*next;
	unsigned users;
	bool registered;
	bool unregistering;
};

struct typec_mux_dev{
	device*provider;
	fdt tree;
	int node;
	const char*name;
	typec_mux_set_fn set;
	void*driver_data;
	mutex lock;
	typec_mux_dev*next;
	unsigned users;
	bool registered;
	bool unregistering;
};

struct typec_retimer_dev{
	device*provider;
	fdt tree;
	int node;
	const char*name;
	typec_retimer_set_fn set;
	void*driver_data;
	mutex lock;
	typec_retimer_dev*next;
	unsigned users;
	bool registered;
	bool unregistering;
};

struct typec_switch{
	typec_switch_dev*devices[TYPEC_MAX_CONNECTIONS];
	unsigned count;
};

struct typec_mux{
	typec_mux_dev*devices[TYPEC_MAX_CONNECTIONS];
	unsigned count;
};

struct typec_retimer{
	typec_retimer_dev*devices[TYPEC_MAX_CONNECTIONS];
	unsigned count;
};

#endif
