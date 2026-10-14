/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KERNEL_CONNECTIONS_I2C_ALGO_BIT_H
#define KERNEL_CONNECTIONS_I2C_ALGO_BIT_H

#include <kernel/connections/i2c.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Line callbacks return zero or native positive errno. */
struct i2c_algo_bit_data {
	void *data;
	int (*setsda)(void *data, bool high);
	int (*setscl)(void *data, bool high);
	int (*getsda)(void *data, bool *high);
	int (*getscl)(void *data, bool *high);
	unsigned int udelay;
	unsigned int timeout_ms;
	int cleanup_error;
};

extern const i2c_algorithm i2c_bit_algo;
int i2c_bit_add_bus(i2c_adapter *adapter);

#ifdef __cplusplus
}
#endif
#endif
