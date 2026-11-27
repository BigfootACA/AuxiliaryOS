/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_CONNECTIONS_I2C_CORE_PRIVATE_H
#define KERNEL_DRIVERS_CONNECTIONS_I2C_CORE_PRIVATE_H

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <list.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>
#include <kernel/core/spinlock.h>
#include <kernel/task/task.h>
#include <kernel/task/sync.h>
#include <kernel/time/timer.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/connections/i2c.h>
#include "../i2c-internal.h"

extern spinlock i2c_lock;
extern i2c_client*clients;
extern i2c_adapter *i2c_adapters;
bool i2c_remote_addr_busy_locked(i2c_adapter *adapter, uint16_t address);
bool i2c_remote_adapter_busy_locked(i2c_adapter *adapter);
extern i2c_driver*i2c_drivers;
extern int i2c_bind_client(i2c_client*client);
#ifdef CONFIG_FULL_SELFTEST
extern void i2c_enumerate_test_fail_after(int children);
extern void i2c_enumerate_test_hold_owner(bool hold);
extern void i2c_mux_test_fail_after(int adapters);
#endif

#endif
