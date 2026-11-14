/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_TESTS_FIXTURES_SENSOR_SIM_H
#define _KERNEL_TESTS_FIXTURES_SENSOR_SIM_H
#include<kernel/core/driver.h>
#include<kernel/task/sync.h>
#include<kernel/sensors/sensor.h>

struct sensor_sim{
	struct sensor_device sensor;
	struct device*dev;
	struct sensor_channel_spec channels[4];
	int64_t raw[4];
	unsigned int reads;
	int error;
	int of_xlate_error;
	int write_error;
	int threshold_error;
	int threshold_calls;
	int64_t threshold_low;
	int64_t threshold_high;
	int64_t threshold_hysteresis;
	completion*block_entered;
	completion*block_release;
	bool block_read,block_write,block_xlate,block_threshold;
	uint64_t min_period_ns,max_period_ns;
	uint32_t fifo_max;
	bool configured;
};

struct sensor_sim_dt{
	fdt tree;
	fdt*tree_slot;
	void*tree_storage;
	of_node provider;
	of_node consumer;
};

extern int sensor_sim_init(struct sensor_sim*sim,const struct sensor_channel_spec*channels,unsigned int count);
extern int sensor_sim_register(struct sensor_sim*sim);
extern void sensor_sim_unregister(struct sensor_sim*sim);
extern void sensor_sim_destroy(struct sensor_sim*sim,struct sensor_sim_dt*fixture);
extern int sensor_sim_dt_init(struct sensor_sim_dt*fixture,struct sensor_sim*sim,bool zero_cells);
extern void sensor_sim_dt_free(struct sensor_sim_dt*fixture);

#endif
