/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_POWER_SUPPLY_H
#define _KERNEL_POWER_SUPPLY_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

typedef struct device device;
typedef union of_node of_node;
typedef struct power_supply power_supply;
typedef struct power_supply_desc power_supply_desc;
typedef struct power_supply_config power_supply_config;
typedef struct power_supply_battery_info power_supply_battery_info;

enum power_supply_type{
	POWER_SUPPLY_TYPE_UNKNOWN,
	POWER_SUPPLY_TYPE_BATTERY,
	POWER_SUPPLY_TYPE_UPS,
	POWER_SUPPLY_TYPE_MAINS,
	POWER_SUPPLY_TYPE_USB,
	POWER_SUPPLY_TYPE_USB_DCP,
	POWER_SUPPLY_TYPE_USB_CDP,
	POWER_SUPPLY_TYPE_USB_ACA,
	POWER_SUPPLY_TYPE_USB_TYPE_C,
	POWER_SUPPLY_TYPE_USB_PD,
	POWER_SUPPLY_TYPE_USB_PD_DRP,
	POWER_SUPPLY_TYPE_APPLE_BRICK_ID,
	POWER_SUPPLY_TYPE_WIRELESS,
};

enum power_supply_status{
	POWER_SUPPLY_STATUS_UNKNOWN,
	POWER_SUPPLY_STATUS_CHARGING,
	POWER_SUPPLY_STATUS_DISCHARGING,
	POWER_SUPPLY_STATUS_NOT_CHARGING,
	POWER_SUPPLY_STATUS_FULL,
};

enum power_supply_charge_type{
	POWER_SUPPLY_CHARGE_TYPE_UNKNOWN,
	POWER_SUPPLY_CHARGE_TYPE_NONE,
	POWER_SUPPLY_CHARGE_TYPE_TRICKLE,
	POWER_SUPPLY_CHARGE_TYPE_FAST,
	POWER_SUPPLY_CHARGE_TYPE_STANDARD,
	POWER_SUPPLY_CHARGE_TYPE_ADAPTIVE,
	POWER_SUPPLY_CHARGE_TYPE_CUSTOM,
	POWER_SUPPLY_CHARGE_TYPE_LONGLIFE,
};

enum power_supply_health{
	POWER_SUPPLY_HEALTH_UNKNOWN,
	POWER_SUPPLY_HEALTH_GOOD,
	POWER_SUPPLY_HEALTH_OVERHEAT,
	POWER_SUPPLY_HEALTH_DEAD,
	POWER_SUPPLY_HEALTH_OVERVOLTAGE,
	POWER_SUPPLY_HEALTH_UNSPEC_FAILURE,
	POWER_SUPPLY_HEALTH_COLD,
	POWER_SUPPLY_HEALTH_WATCHDOG_TIMER_EXPIRE,
	POWER_SUPPLY_HEALTH_SAFETY_TIMER_EXPIRE,
	POWER_SUPPLY_HEALTH_OVERCURRENT,
	POWER_SUPPLY_HEALTH_CALIBRATION_REQUIRED,
	POWER_SUPPLY_HEALTH_WARM,
	POWER_SUPPLY_HEALTH_COOL,
	POWER_SUPPLY_HEALTH_HOT,
};

enum power_supply_technology{
	POWER_SUPPLY_TECHNOLOGY_UNKNOWN,
	POWER_SUPPLY_TECHNOLOGY_NiMH,
	POWER_SUPPLY_TECHNOLOGY_LION,
	POWER_SUPPLY_TECHNOLOGY_LIPO,
	POWER_SUPPLY_TECHNOLOGY_LiFe,
	POWER_SUPPLY_TECHNOLOGY_NiCd,
	POWER_SUPPLY_TECHNOLOGY_LiMn,
};

enum power_supply_capacity_level{
	POWER_SUPPLY_CAPACITY_LEVEL_UNKNOWN,
	POWER_SUPPLY_CAPACITY_LEVEL_CRITICAL,
	POWER_SUPPLY_CAPACITY_LEVEL_LOW,
	POWER_SUPPLY_CAPACITY_LEVEL_NORMAL,
	POWER_SUPPLY_CAPACITY_LEVEL_HIGH,
	POWER_SUPPLY_CAPACITY_LEVEL_FULL,
};

enum power_supply_usb_type{
	POWER_SUPPLY_USB_TYPE_UNKNOWN,
	POWER_SUPPLY_USB_TYPE_SDP,
	POWER_SUPPLY_USB_TYPE_DCP,
	POWER_SUPPLY_USB_TYPE_CDP,
	POWER_SUPPLY_USB_TYPE_ACA,
	POWER_SUPPLY_USB_TYPE_C,
	POWER_SUPPLY_USB_TYPE_PD,
	POWER_SUPPLY_USB_TYPE_PD_DRP,
	POWER_SUPPLY_USB_TYPE_PD_PPS,
	POWER_SUPPLY_USB_TYPE_APPLE_BRICK_ID,
};

enum power_supply_property{
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_CHARGE_TYPE,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_CYCLE_COUNT,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_VOLTAGE_MIN,
	POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN,
	POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN,
	POWER_SUPPLY_PROP_VOLTAGE_OCV,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_AVG,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CURRENT_AVG,
	POWER_SUPPLY_PROP_POWER_NOW,
	POWER_SUPPLY_PROP_POWER_AVG,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CHARGE_EMPTY_DESIGN,
	POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_CHARGE_EMPTY,
	POWER_SUPPLY_PROP_CHARGE_NOW,
	POWER_SUPPLY_PROP_CHARGE_COUNTER,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_CAPACITY_LEVEL,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW,
	POWER_SUPPLY_PROP_TIME_TO_EMPTY_AVG,
	POWER_SUPPLY_PROP_TIME_TO_FULL_NOW,
	POWER_SUPPLY_PROP_TIME_TO_FULL_AVG,
	POWER_SUPPLY_PROP_ENERGY_FULL_DESIGN,
	POWER_SUPPLY_PROP_ENERGY_FULL,
	POWER_SUPPLY_PROP_ENERGY_EMPTY,
	POWER_SUPPLY_PROP_ENERGY_NOW,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
	POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT,
	POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT,
	POWER_SUPPLY_PROP_USB_TYPE,
	POWER_SUPPLY_PROP_MANUFACTURER,
	POWER_SUPPLY_PROP_MODEL_NAME,
	POWER_SUPPLY_PROP_SERIAL_NUMBER,
	POWER_SUPPLY_PROP_INTERNAL_RESISTANCE,
	POWER_SUPPLY_PROP_STATE_OF_HEALTH,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD,
	POWER_SUPPLY_PROP_MANUFACTURE_YEAR,
	POWER_SUPPLY_PROP_MANUFACTURE_MONTH,
	POWER_SUPPLY_PROP_MANUFACTURE_DAY,
	POWER_SUPPLY_PROP_INPUT_SUSPEND,
};

union power_supply_propval{
	int intval;
	int64_t int64val;
	const char*strval;
};

typedef int(*power_supply_get_fn)(
	power_supply*psy,enum power_supply_property property,union power_supply_propval*value
);
typedef int(*power_supply_set_fn)(
	power_supply*psy,enum power_supply_property property,const union power_supply_propval*value
);

struct power_supply_desc{
	const char*name;
	enum power_supply_type type;
	const enum power_supply_property*properties;
	size_t num_properties;
	uint32_t usb_types;
	power_supply_get_fn get_property;
	power_supply_set_fn set_property;
	int(*set_charge_current)(power_supply*psy,unsigned microamp);
	int(*set_charge_voltage)(power_supply*psy,unsigned microvolt);
	int(*property_is_writeable)(
		power_supply*psy,enum power_supply_property property
	);
	/* The bus current a USB device port was granted; called locked, must not sleep. */
	void(*usb_grant)(power_supply*psy,unsigned milliamps);
};

struct power_supply_config{
	device*dev;
	of_node*of_node;
	void*driver_data;
};

struct power_supply{
	const power_supply_desc*desc;
	device*dev;
	of_node*of_node;
	void*driver_data;
	power_supply*next;
	/* The files published under /sys/class/power_supply/<name>/. */
	struct power_supply_sysfs_file**sysfs_files;
	size_t sysfs_count;
	uint64_t change_generation;
	/* Published ipcbus object, owned by the power-supply core. */
	void*ipcbus;
	unsigned users;
	bool removing;
	bool registered;
};

struct power_supply_battery_info{
	int technology;
	int charge_full_design_uah;
	int charge_empty_design_uah;
	int energy_full_design_uwh;
	int voltage_min_design_uv;
	int voltage_max_design_uv;
	int constant_charge_current_max_ua;
	int constant_charge_voltage_max_uv;
	int charge_term_current_ua;
};

extern power_supply*power_supply_register(
	device*dev,const power_supply_desc*desc,const power_supply_config*config
);
extern int power_supply_unregister(power_supply*psy);
extern power_supply*power_supply_find_by_name(const char*name);
extern power_supply*power_supply_get_by_node(const of_node*node);
extern void power_supply_put(power_supply*psy);
extern void power_supply_for_each(void (*visit)(power_supply *, void *), void *data);
extern int power_supply_set_current_split(
	power_supply*main,power_supply*parallel,int total_ua,int parallel_ua
);
extern int power_supply_set_charge_voltage(power_supply*psy,unsigned microvolt);
extern int power_supply_get_property(
	power_supply*psy,enum power_supply_property property,union power_supply_propval*value
);
extern int power_supply_set_property(
	power_supply*psy,enum power_supply_property property,const union power_supply_propval*value
);
extern int power_supply_property_is_writeable(power_supply*psy,enum power_supply_property property);
extern void power_supply_changed(power_supply*psy);
/*
 * A USB device port was granted milliamps by the host. With a target it sets
 * that supply's input limit, as Linux usb-psy-name; otherwise every USB
 * charger's usb_grant decides whether its detection allows the grant.
 */
extern void power_supply_usb_grant(const char*target,unsigned milliamps);
extern unsigned power_supply_usb_grant_get(void);
extern void*power_supply_get_drvdata(power_supply*psy);
extern int power_supply_get_battery_info(power_supply*psy,power_supply_battery_info**info);
extern void power_supply_put_battery_info(power_supply*psy,power_supply_battery_info*info);

#endif
