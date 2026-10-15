/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_NET_PCS_XPCS_H
#define KERNEL_NET_PCS_XPCS_H

#include <kernel/net/mdio.h>
#include <kernel/core/driver.h>
#include <kernel/core/regmap.h>

/* Keep the dedicated byte-addressed map and parent alive until destroy succeeds. */
extern struct mii_bus *xpcs_regmap_mdiobus_create(struct device *parent,
						       struct regmap *map, bool indirect);
/* Busy teardown retains the same bus; success clears the owner's pointer. */
extern int xpcs_regmap_mdiobus_destroy(struct mii_bus **bus);

#endif
