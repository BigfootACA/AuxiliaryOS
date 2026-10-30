/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_I2C_INTERNAL_H
#define _KERNEL_DRIVERS_I2C_INTERNAL_H

#include<kernel/connections/i2c.h>

extern int i2c_dev_add_adapter(i2c_adapter*adap);
extern int i2c_dev_remove_adapter(i2c_adapter*adap);
extern int i2c_bus_add_adapter(i2c_adapter*adap);
extern void i2c_bus_remove_adapter(i2c_adapter*adap);
extern void i2c_bus_clients_changed(i2c_adapter*adap);

#endif
