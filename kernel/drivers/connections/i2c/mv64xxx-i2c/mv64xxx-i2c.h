/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KERNEL_DRIVERS_CONNECTIONS_I2C_MV64XXX_I2C_H
#define KERNEL_DRIVERS_CONNECTIONS_I2C_MV64XXX_I2C_H

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<string.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/connections/i2c.h>

typedef struct clk clk;
typedef struct reset_control reset_control;

typedef struct mv64xxx_i2c_profile{
	uint8_t address;
	uint8_t extended_address;
	uint8_t data;
	uint8_t control;
	uint8_t status;
	uint8_t clock;
	uint8_t soft_reset;
	bool irq_clear_inverted;
	bool clock_n_base_zero;
	bool repeated_start_delay;
	bool offload;
}mv64xxx_i2c_profile;

typedef struct mv64xxx_i2c{
	device*dev;
	const mv64xxx_i2c_profile*profile;
	uint8_t*base;
	uint32_t input_hz;
	uint32_t bus_hz;
	clk*clock;
	clk*reg_clock;
	reset_control*reset;
	spinlock state_lock;
	completion complete;
	i2c_msg*msgs;
	size_t pos;
	int num_msgs;
	int current;
	int completed;
	int result;
	unsigned irq;
	irq_type irq_type;
	bool active;
	bool irq_claimed;
	bool irq_armed;
	bool clock_enabled;
	bool reg_clock_enabled;
	bool reset_deasserted;
	bool hardware_initialized;
	bool repeated_start_delay;
	bool offload_active;
	bool ten_bit_restart;
	i2c_adapter adapter;
}mv64xxx_i2c;

extern bool mv64xxx_i2c_irq(unsigned irq,void*arg);
extern int mv64xxx_i2c_hw_init(mv64xxx_i2c*d);
extern void mv64xxx_i2c_quiesce(mv64xxx_i2c*d);
extern bool mv64xxx_i2c_can_offload(mv64xxx_i2c*d,i2c_msg*msgs,int count);
extern void mv64xxx_i2c_offload_reset(mv64xxx_i2c*d);
extern void mv64xxx_i2c_offload_quiesce(mv64xxx_i2c*d);
extern void mv64xxx_i2c_offload_start_locked(mv64xxx_i2c*d);
extern bool mv64xxx_i2c_offload_irq_locked(mv64xxx_i2c*d);
extern void mv64xxx_i2c_offload_abort_locked(mv64xxx_i2c*d,int result);
extern const i2c_algorithm mv64xxx_i2c_algorithm;

#endif
