// SPDX-License-Identifier: GPL-2.0
/* Synopsys XPCS regmap transport, adapted from Linux pcs-xpcs-regmap.c. */
/* Copyright (C) 2026 RISCstar Solutions. Copyright (C) 2024 Serge Semin. */
#include <kernel/net/pcs-xpcs.h>
#include <stdio.h>

#define XPCS_VIEWPORT 0x3fcU
#define XPCS_DIRECT_LAST 0x7ffffcU
#define XPCS_VEND2 31U

struct xpcs_regmap_bus {
	struct xpcs_regmap_bus *next;
	mii_bus *bus;
	regmap *map;
	bool indirect, ready, draining;
};

static spinlock xpcs_maps_lock = spinlock_initiator;
static struct xpcs_regmap_bus *xpcs_maps;

static int xpcs_register(mii_bus *bus, int addr, int devad, unsigned int reg,
			 bool write, uint16_t data)
{
	struct xpcs_regmap_bus *context = bus->private;
	uint32_t csr, value;
	int r;

	if (addr != 0)
		return -ENODEV;
	if (devad < 0 || devad >= 32 || reg > UINT16_MAX)
		return -EINVAL;
	csr = ((uint32_t)devad << 16) | reg;
	if (context->indirect) {
		r = regmap_write(context->map, XPCS_VIEWPORT, csr >> 8);
		if (r)
			return r < 0 ? r : -r;
		csr &= 0xffU;
	}
	if (write)
		r = regmap_write(context->map, csr * 4, data);
	else
		r = regmap_read(context->map, csr * 4, &value);
	if (r)
		return r < 0 ? r : -r;
	return write ? 0 : (int)(value & UINT16_MAX);
}

static int xpcs_read(mii_bus *bus, int addr, int reg)
{
	if (reg < 0 || reg >= 32)
		return -EINVAL;
	return xpcs_register(bus, addr, XPCS_VEND2, (unsigned int)reg, false, 0);
}

static int xpcs_write(mii_bus *bus, int addr, int reg, uint16_t value)
{
	if (reg < 0 || reg >= 32)
		return -EINVAL;
	return xpcs_register(bus, addr, XPCS_VEND2, (unsigned int)reg, true, value);
}

static int xpcs_read_c45(mii_bus *bus, int addr, int devad, uint16_t reg)
{
	return xpcs_register(bus, addr, devad, reg, false, 0);
}

static int xpcs_write_c45(mii_bus *bus, int addr, int devad,
			 uint16_t reg, uint16_t value)
{
	return xpcs_register(bus, addr, devad, reg, true, value);
}

static void xpcs_unlink(struct xpcs_regmap_bus *context)
{
	struct xpcs_regmap_bus **at;

	for (at = &xpcs_maps; *at && *at != context; at = &(*at)->next)
		;
	assert(*at == context);
	*at = context->next;
}

mii_bus *xpcs_regmap_mdiobus_create(device *parent, regmap *map, bool indirect)
{
	struct xpcs_regmap_bus *context, *it;
	mii_bus *bus;
	int r;

	if (!parent || !map || !map->registered || map->config.reg_bits != 32 ||
	    map->config.val_bits != 32 || map->config.reg_stride != 4 ||
	    map->config.max_register < (indirect ? XPCS_VIEWPORT : XPCS_DIRECT_LAST)) {
		SETERR(EINVAL);
		return NULL;
	}
	context = zalloc(sizeof(*context));
	if (!context) {
		SETERR(ENOMEM);
		return NULL;
	}
	bus = mdiobus_alloc();
	if (!bus) {
		free(context);
		SETERR(ENOMEM);
		return NULL;
	}
	context->bus = bus;
	context->map = map;
	context->indirect = indirect;
	bus->parent = parent;
	bus->private = context;
	bus->phy_mask = UINT32_MAX;
	bus->of_node.node = -1;
	bus->read = xpcs_read;
	bus->write = xpcs_write;
	bus->read_c45 = xpcs_read_c45;
	bus->write_c45 = xpcs_write_c45;
	snprintf(bus->name, sizeof(bus->name), "DesignWare XPCS registers");
	snprintf(bus->id, sizeof(bus->id), "xpcs-%p", (void *)bus);
	spinlock_lock(&xpcs_maps_lock);
	for (it = xpcs_maps; it && it->map != map; it = it->next)
		;
	if (it) {
		spinlock_unlock(&xpcs_maps_lock);
		r = EBUSY;
		goto fail;
	}
	context->next = xpcs_maps;
	xpcs_maps = context;
	spinlock_unlock(&xpcs_maps_lock);
	r = mdiobus_register(bus);
	spinlock_lock(&xpcs_maps_lock);
	if (r)
		xpcs_unlink(context);
	else
		context->ready = true;
	spinlock_unlock(&xpcs_maps_lock);
	if (r)
		goto fail;
	errno = 0;
	return bus;
fail:
	mdiobus_free(bus);
	free(context);
	SETERR(r);
	return NULL;
}

int xpcs_regmap_mdiobus_destroy(mii_bus **owner)
{
	struct xpcs_regmap_bus *context;
	mii_bus *bus;
	int r;

	if (!owner)
		return EINVAL;
	bus = *owner;
	if (!bus)
		return 0;
	spinlock_lock(&xpcs_maps_lock);
	for (context = xpcs_maps; context && context->bus != bus; context = context->next)
		;
	if (!context || !context->ready || context->draining) {
		r = context ? EBUSY : EINVAL;
		spinlock_unlock(&xpcs_maps_lock);
		return r;
	}
	context->draining = true;
	spinlock_unlock(&xpcs_maps_lock);
	r = mdiobus_unregister(bus);
	if (r == ENOENT && bus->unregistering && !bus->registered)
		r = 0;
	spinlock_lock(&xpcs_maps_lock);
	if (r)
		context->draining = false;
	else
		xpcs_unlink(context);
	spinlock_unlock(&xpcs_maps_lock);
	if (r)
		return r;
	bus->private = NULL;
	mdiobus_free(bus);
	free(context);
	*owner = NULL;
	return 0;
}
