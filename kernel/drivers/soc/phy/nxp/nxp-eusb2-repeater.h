/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NXP_EUSB2_REPEATER_H
#define NXP_EUSB2_REPEATER_H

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

#define NXP_EUSB2_SUPPLY_COUNT 2
#define NXP_EUSB2_MAX_OVERRIDES 256
#define NXP_EUSB2_STARTUP_US 1500

struct nxp_eusb2_cfg {
	const char *const *supplies;
	const uint32_t *loads;
	unsigned int supply_count;
	bool reset_assert;
	bool reset_deassert;
};

struct nxp_eusb2 {
	struct device *dev;
	struct i2c_device connection;
	struct regmap *map;
	struct gpio_desc *reset;
	struct regulator *supplies[NXP_EUSB2_SUPPLY_COUNT];
	const struct nxp_eusb2_cfg *cfg;
	uint32_t *overrides;
	unsigned int override_count;
	struct phy lane;
	struct phy *lanes[1];
	struct phy_provider provider;
	unsigned int enabled;
	unsigned int loaded;
	bool initialized;
};

extern int nxp_eusb2_parse_overrides(struct nxp_eusb2 *repeater);
extern int nxp_eusb2_power_on(struct nxp_eusb2 *repeater);
extern int nxp_eusb2_power_off(struct nxp_eusb2 *repeater);
extern int nxp_eusb2_reset(struct nxp_eusb2 *repeater, bool deassert);
extern int nxp_eusb2_write_overrides(struct nxp_eusb2 *repeater);
extern int nxp_eusb2_init(struct phy *lane);
extern int nxp_eusb2_exit(struct phy *lane);
extern int nxp_eusb2_release(struct nxp_eusb2 *repeater);

#endif
