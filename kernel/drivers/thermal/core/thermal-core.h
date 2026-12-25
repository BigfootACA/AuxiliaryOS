/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_THERMAL_CORE_THERMAL_CORE_H
#define KERNEL_DRIVERS_THERMAL_CORE_THERMAL_CORE_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/sensors/thermal.h>
#include<kernel/time/timer.h>

struct ipcbus_kread;

#define THERMAL_POLL_DEFAULT_MS 1000U
#define THERMAL_RETRY_MAX_MS 60000U
#define THERMAL_READ_WARN_MS 10000U

struct ipcbus_writer;

typedef enum thermal_trip_type{
	THERMAL_TRIP_ACTIVE,
	THERMAL_TRIP_PASSIVE,
	THERMAL_TRIP_HOT,
	THERMAL_TRIP_CRITICAL,
	THERMAL_TRIP_UNKNOWN,
}thermal_trip_type;

typedef struct thermal_trip{
	int node;
	int temperature;
	int hysteresis;
	thermal_trip_type type;
	bool tripped;
	bool critical_reported;
}thermal_trip;

typedef struct thermal_map{
	int node;
	int cooling_node;
	unsigned trip;
	uint32_t lower;
	uint32_t upper;
	unsigned resolved_lower;
	unsigned resolved_upper;
	thermal_cooling_device*cooling;
	bool limits_warned;
}thermal_map;

typedef struct thermal_zone{
	fdt tree;
	const char*name;
	int node;
	int sensor_node;
	unsigned id;
	void*ipcbus;
	struct sysfs_attribute**sysfs_files;
	size_t sysfs_count;
	unsigned sysfs_callbacks;
	wait_queue sysfs_wait;
	uint32_t sensor_channel;
	unsigned polling_delay_ms;
	unsigned passive_delay_ms;
	unsigned retry_delay_ms;
	uint64_t retry_at;
	struct sensor_channel*native_sensor;
	mutex trip_lock;
	thermal_trip*trips;
	thermal_map*maps;
	unsigned trip_count;
	unsigned map_count;
	bool sensor_has_channel;
	bool tracks_low;
	bool tracks_low_from_dt;
	bool read_error_reported;
	struct thermal_zone*next;
}thermal_zone;

typedef struct thermal_tree{
	fdt tree;
	fdt*holder;
	struct thermal_tree*next;
}thermal_tree;

extern mutex thermal_registry_lock;
extern thermal_cooling_device*thermal_cooling_devices;
extern thermal_zone*thermal_zones;
extern thermal_tree*thermal_trees;
extern task*thermal_worker;

extern int thermal_lock(mutex*lock);
extern void thermal_ref_get(unsigned*users);
extern void thermal_ref_put(unsigned*users);
extern bool thermal_same_provider(device*dev,fdt tree,int node);
extern int thermal_parse_tree_locked(device*dev);
/* Call after all providers using tree are unregistered, before its DTB is freed. */
extern void thermal_tree_release(fdt tree);
/* Caller holds thermal_governor_lock and thermal_registry_lock. */
extern void thermal_tree_release_locked(fdt tree);
extern void thermal_parse_test_set_hook(int(*hook)(thermal_zone*));
extern void thermal_rebind_test_set_hook(void(*hook)(uint64_t));
extern void thermal_rebind_test_generation_bump(void);
extern uint64_t thermal_rebind_test_generation(void);
extern uint64_t thermal_rebind_test_completed_generation(void);
extern int thermal_resolve_limits(
	uint32_t lower,uint32_t upper,unsigned maximum,
	unsigned*out_lower,unsigned*out_upper
);
extern void thermal_rebind_locked(void);
extern unsigned thermal_update_zone(thermal_zone*zone);
/* One governor round of a cooling device: begin, the zones, then step, which returns the next delay. */
extern void thermal_cooling_begin(thermal_cooling_device*cooling);
extern unsigned thermal_cooling_step(thermal_cooling_device*cooling,unsigned delay);
extern int thermal_zone_sysfs_add(thermal_zone*zone);
extern int thermal_zone_bus_add(thermal_zone*zone);
extern void thermal_zone_bus_remove(thermal_zone*zone);
extern void thermal_zone_bus_event(thermal_zone*zone,unsigned trip,
	bool rising,int temperature,const char*type);
extern int thermal_zone_sysfs_remove(thermal_zone*zone);
extern int thermal_cooling_sysfs_add(thermal_cooling_device*cooling);
extern int thermal_cooling_sysfs_remove(thermal_cooling_device*cooling);
extern int thermal_cooling_bus_add(thermal_cooling_device*cooling);
extern void thermal_cooling_bus_remove(thermal_cooling_device*cooling);
extern void thermal_cooling_bus_changed(thermal_cooling_device*cooling);

#endif
