/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_SENSORS_THERMAL_H
#define KERNEL_SENSORS_THERMAL_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/sensors/sensor.h>

#define THERMAL_NO_LIMIT UINT32_MAX
#define THERMAL_MAX_LIMIT (UINT32_MAX-1U)

typedef struct device device;
typedef struct thermal_device thermal_device;
typedef struct thermal_sensor thermal_sensor;
typedef struct thermal_ops thermal_ops;
typedef struct thermal_cooling_device thermal_cooling_device;
typedef struct thermal_cooling_device_ops thermal_cooling_device_ops;

typedef struct thermal_unavailable_provider{
	const char*compatible;
	const char*reason;
}thermal_unavailable_provider;

struct thermal_ops{
	/* A provider that serves only some of its channel range tells which; none means all of it. */
	bool(*owns_channel)(thermal_device*thermal,unsigned channel);
	int(*get_temp)(thermal_device*thermal,unsigned channel,int*millidegrees);
	int(*set_high_trip)(thermal_device*thermal,unsigned channel,int millidegrees);
	/* INT_MIN/INT_MAX omit the lower/upper bound. Return 0 only if all
	 * requested bounds can notify the governor, or EOPNOTSUPP otherwise. */
	int(*set_trips)(thermal_device*thermal,unsigned channel,int low,int high);
	bool(*tracks_low)(thermal_device*thermal,unsigned channel);
};

struct thermal_device{
	const char*name;
	device*dev;
	const thermal_ops*ops;
	void*private;
	unsigned channel_base;
	unsigned channels;
	mutex lock;
	bool registered;
	bool unregistering;
	struct sensor_device native_sensor;
	struct sensor_channel_spec*native_channels;
	const enum sensor_type*native_types;
	enum sensor_class native_class;
	bool native_registered;
};

struct thermal_sensor{
	struct sensor_channel*native;
	device*consumer;
};

struct thermal_cooling_device_ops{
	int(*get_max_state)(thermal_cooling_device*cooling,unsigned*state);
	int(*get_cur_state)(thermal_cooling_device*cooling,unsigned*state);
	int(*set_cur_state)(thermal_cooling_device*cooling,unsigned state);
};

struct thermal_cooling_device{
	const char*name;
	device*dev;
	const thermal_cooling_device_ops*ops;
	void*private;
	mutex lock;
	unsigned id;
	/* Published ipcbus object, owned by the thermal core. */
	void*ipcbus;
	unsigned policy_vote;
	struct sysfs_attribute**sysfs_files;
	size_t sysfs_count;
	unsigned sysfs_callbacks;
	wait_queue sysfs_wait;
	thermal_cooling_device*next;
	unsigned users;
	unsigned governor_current;
	unsigned governor_target;
	bool registered;
	bool unregistering;
	bool governor_mapped;
	bool governor_valid;
	bool governor_failed;
	/* A zone of this device could not be read: it may raise the state, not lower it. */
	bool governor_unread;
	bool policy_valid;
};

extern int thermal_device_register(thermal_device*thermal);
extern void thermal_native_sensor_changed(device*dev,bool registered);
extern int thermal_device_unregister(thermal_device*thermal);
extern void thermal_device_update(thermal_device*thermal);
#ifdef CONFIG_SELFTEST
/* How many updates registered devices have asked for. */
extern unsigned thermal_update_requests;
#endif
extern thermal_sensor*thermal_sensor_get(device*consumer,const char*name);
extern thermal_sensor*thermal_sensor_get_index(device*consumer,unsigned index);
extern void thermal_sensor_put(thermal_sensor*sensor);
extern int thermal_sensor_get_temp(thermal_sensor*sensor,int*millidegrees);
extern int thermal_sensor_set_high_trip(thermal_sensor*sensor,int millidegrees);
extern int thermal_cooling_device_register(thermal_cooling_device*cooling);
extern int thermal_cooling_device_unregister(thermal_cooling_device*cooling);
extern int thermal_cooling_get_max_state(thermal_cooling_device*cooling,unsigned*state);
extern int thermal_cooling_get_cur_state(thermal_cooling_device*cooling,unsigned*state);
extern int thermal_cooling_set_cur_state(thermal_cooling_device*cooling,unsigned state);
extern int thermal_cooling_vote(thermal_cooling_device*cooling,unsigned state);

#endif
