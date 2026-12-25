/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_POWER_SUPPLY_PRIVATE_H
#define _KERNEL_DRIVERS_POWER_SUPPLY_PRIVATE_H

#include<kernel/power/power_supply.h>

/* Publishes /sys/class/power_supply/<name>/; the supply is registered already. */
extern int power_supply_sysfs_add(power_supply*psy);
/* EBUSY while a file of the supply is open; nothing is withdrawn then. */
extern int power_supply_sysfs_remove(power_supply*psy);

extern const char*const power_supply_property_names[];
extern const size_t power_supply_property_names_count;
extern const char*const power_supply_type_text[];
extern const size_t power_supply_type_text_count;
extern const char*const power_supply_status_text[];
extern const size_t power_supply_status_text_count;
extern const char*const power_supply_charge_type_text[];
extern const size_t power_supply_charge_type_text_count;
extern const char*const power_supply_health_text[];
extern const size_t power_supply_health_text_count;
extern const char*const power_supply_technology_text[];
extern const size_t power_supply_technology_text_count;
extern const char*const power_supply_capacity_level_text[];
extern const size_t power_supply_capacity_level_text_count;
extern const char*const power_supply_usb_type_text[];
extern const size_t power_supply_usb_type_text_count;

/* Regulator-style hooks keep the object out of the power-supply core. */
extern void power_supply_ipcbus_register(power_supply*psy);
extern void power_supply_ipcbus_unregister(power_supply*psy);
extern void power_supply_ipcbus_changed(power_supply*psy);
extern void power_supply_ipcbus_test_set_get_hook(void(*hook)(void*),
	void*priv);
#define PS_TEST_PUT 0U          /* a reference about to be dropped */
#define PS_TEST_WAKE 1U         /* the last user's put about to wake the removal */
#define PS_TEST_UNREGISTER 2U   /* the removal about to look at the references */
#ifdef CONFIG_SELFTEST
extern void power_supply_ipcbus_test_set_ref_hook(void(*hook)(unsigned stage));
#endif

#endif
