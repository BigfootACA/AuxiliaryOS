/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_POWER_SUPPLY_PRIVATE_H
#define _KERNEL_DRIVERS_POWER_SUPPLY_PRIVATE_H

#include<kernel/power/power_supply.h>

/* Publishes /sys/class/power_supply/<name>/; the supply is registered already. */
extern int power_supply_sysfs_add(power_supply*psy);
/* EBUSY while a file of the supply is open; nothing is withdrawn then. */
extern int power_supply_sysfs_remove(power_supply*psy);

#endif
