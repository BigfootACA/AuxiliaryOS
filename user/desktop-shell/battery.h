/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_DESKTOP_SHELL_BATTERY_H
#define AUXILIARYOS_DESKTOP_SHELL_BATTERY_H

#include <ipcbus.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DESKTOP_SHELL_POWER_SUPPLY_ROOT "/sys/class/power_supply"

typedef struct desktop_shell_battery{
	/* At least one supply of type Battery reported a charge. */
	bool present;
	/* Some battery is charging, or full while still on external power. */
	bool charging;
	/* The charge of all batteries together, 0..100. */
	uint32_t percent;
}desktop_shell_battery;

/*
 * Sums every battery under root (DESKTOP_SHELL_POWER_SUPPLY_ROOT when NULL):
 * charge_now over charge_full where both read, else the reported capacity, so
 * two packs of different size weigh by what they hold.
 */
extern int desktop_shell_battery_read(const char *root,desktop_shell_battery *battery);

/*
 * A subscription that calls back once at first and then whenever a battery
 * changes, for the caller to read again. The power service publishes it: the
 * kernel's own events reach only the services that mediate them.
 */
extern int desktop_shell_battery_watch(int bus,ipcbus_event_cb changed,void *userdata);

#ifdef __cplusplus
}
#endif

#endif
