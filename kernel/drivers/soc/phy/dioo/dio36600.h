/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef DIO36600_H
#define DIO36600_H

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/kernel.h>
#include <kernel/task/sync.h>
#include <kernel/task/task.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/core/regmap.h>
#include <kernel/connections/i2c.h>
#include <kernel/connections/gpio.h>
#include <kernel/power/regulator.h>
#include <kernel/soc/phy.h>

#define DIO36600_REG_RESET_CTRL 0x01
#define DIO36600_SOFT_RESET BIT(0)
#define DIO36600_REG_LINK_CTRL2 0x03
#define DIO36600_AUTO_RESUME_EN BIT(1)
#define DIO36600_REG_USB2_HS_DISC 0x0a
#define DIO36600_REG_REVISION_ID 0x13
#define DIO36600_REG_CHIP_ID_2 0x16
#define DIO36600_CHIP_ID 0x3660
#define DIO36600_STARTUP_US 500

struct dio36600 {
	struct device *dev;
	struct i2c_device connection;
	struct regmap *map;
	struct gpio_desc *reset;
	struct regulator *supplies[2];
	struct phy lane;
	struct phy *lanes[1];
	struct phy_provider provider;
	uint8_t tune_mask[DIO36600_REG_USB2_HS_DISC + 1];
	uint8_t tune_val[DIO36600_REG_USB2_HS_DISC + 1];
	unsigned int enabled, loaded;
	bool reset_requested;
};

int dio36600_acquire_reset(struct dio36600 *dio);
int dio36600_parse_tuning(struct dio36600 *dio);
int dio36600_configure(struct dio36600 *dio);
int dio36600_validate_id(struct dio36600 *dio);

#endif
