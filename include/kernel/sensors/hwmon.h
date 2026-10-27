/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_SENSORS_HWMON_H
#define KERNEL_SENSORS_HWMON_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/task/sync.h>

typedef struct device device;
typedef struct hwmon_device hwmon_device;
typedef struct hwmon_ops hwmon_ops;
typedef struct hwmon_channel_info hwmon_channel_info;
typedef enum hwmon_sensor_type hwmon_sensor_type;

enum hwmon_sensor_type{
	HWMON_SENSOR_VOLTAGE,
	HWMON_SENSOR_TEMPERATURE,
	HWMON_SENSOR_CURRENT,
	HWMON_SENSOR_POWER,
	HWMON_SENSOR_HUMIDITY,
	HWMON_SENSOR_RESISTANCE,
	HWMON_SENSOR_FAN,
	HWMON_SENSOR_PWM,
	HWMON_SENSOR_PRESSURE,
	HWMON_SENSOR_MAX,
};

struct hwmon_channel_info{
	hwmon_sensor_type type;
	unsigned number;
	const char*label;
};

struct hwmon_ops{
	/* Voltage is mV, temperature mC, current mA, power uW, resistance ohms. */
	int(*read)(hwmon_device*hwmon,unsigned channel,int64_t*value);
};

struct hwmon_device{
	const char*name;
	device*dev;
	const hwmon_ops*ops;
	const hwmon_channel_info*channel_info;
	void*private;
	size_t channel_count;
	unsigned id;
	struct sysfs_attribute**sysfs_files;
	size_t sysfs_count;
	mutex lock;
	hwmon_device*next;
	unsigned users;
	bool registered;
	bool unregistering;
};

extern int hwmon_device_register(hwmon_device*hwmon);
extern int hwmon_device_unregister(hwmon_device*hwmon);
extern hwmon_device*hwmon_device_get(const char*name);
extern int hwmon_device_put(hwmon_device*hwmon);
extern int hwmon_read(hwmon_device*hwmon,unsigned channel,int64_t*value);
extern int hwmon_channel_get_info(hwmon_device*hwmon,unsigned channel,hwmon_channel_info*info);

#endif
