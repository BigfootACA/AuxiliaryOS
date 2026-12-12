/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_POWER_REGULATOR_CORE_REGULATOR_PRIVATE_H
#define KERNEL_DRIVERS_POWER_REGULATOR_CORE_REGULATOR_PRIVATE_H

#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/power/regulator.h>

#define REGULATOR_MAX_DEPTH 32

struct regulator_dev{
	const regulator_desc*desc;
	const char*name;
	device*dev;
	of_node of_node;
	of_node supply_of_node;
	void*driver_data;
	regulation_constraints constraints;
	regulator_dev*supply;
	regulator_notifier*notifiers;
	regulator*consumers;
	mutex lock;
	unsigned id;
	/* Published ipcbus object, owned by the regulator core. */
	void*ipcbus;
	struct sysfs_attribute**sysfs_files;
	size_t sysfs_count;
	unsigned use_count;
	unsigned open_count;
	int load_uA;
	bool registered;
	/*
	 * Published as on (boot-on/always-on) while its supply was not yet
	 * registered: firmware left it running, but this processor still owes
	 * the rail its enable and voltage request.
	 */
	bool enable_deferred;
};

struct regulator{
	regulator_dev*rdev;
	device*consumer;
	mutex enable_lock;
	int load_uA;
	unsigned enable_count;
	regulator*next;
	int min_uV,max_uV;
	bool voltage_set;
};

extern int regulator_voltage_at(regulator_dev*rdev,unsigned selector);
extern bool regulator_voltage_allowed(regulator_dev*rdev,int uv);
extern int regulator_rdev_voltage(regulator_dev*rdev);
extern int regulator_rdev_enabled(regulator_dev*rdev);
extern int regulator_rdev_mode(regulator_dev*rdev);
extern int regulator_sysfs_add(regulator_dev*rdev);
extern int regulator_sysfs_withdraw(regulator_dev*rdev);
extern int regulator_sysfs_restore(regulator_dev*rdev);
extern void regulator_sysfs_discard(regulator_dev*rdev);
extern void regulator_ipcbus_register(regulator_dev*rdev);
extern void regulator_ipcbus_unregister(regulator_dev*rdev);
extern void regulator_ipcbus_changed(regulator_dev*rdev);

#endif
