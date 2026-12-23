// SPDX-License-Identifier: GPL-2.0
/* Copyright (C) 2026 RISCstar Solutions Corporation. All rights reserved. */
/* Common PCI resources shared by the two embedded Ethernet functions. */

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/driver.h>
#include <kernel/core/spinlock.h>
#include <kernel/mm/mmio.h>
#include <kernel/soc/dma.h>
#include <kernel/soc/iommu.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include "tc956x-private.h"

static spinlock tc956x_lock = spinlock_initiator;
static struct tc956x_chip *tc956x_chips;
static struct tc956x_function *tc956x_functions;

static struct tc956x_function *tc956x_find_function(device *dev)
{
	struct tc956x_function *function;

	for (function = tc956x_functions; function; function = function->next)
		if (function->dev == dev && function->state != TC956X_RETIRED)
			return function;
	return NULL;
}

static bool tc956x_generic_done(const struct tc956x_function *function)
{
	device *dev = function->dev;

	/* A clean probe rollback can finish without reaching STOPPED. */
	return function->state == TC956X_REMOVED &&
		(dev->status == DEVICE_STOPPED || dev->status == DEVICE_FAILED ||
		 dev->status == DEVICE_DEFERRED) &&
		!dev->remove_pending && !dev->unregistering && !dev->remove_running;
}

static void tc956x_retire_secondary(struct tc956x_chip *chip)
{
	struct tc956x_function *function = chip->functions[1];

	if (function && tc956x_generic_done(function)) {
		function->internal_lease = false;
		function->state = TC956X_RETIRED;
		chip->functions[1] = NULL;
	}
}

static struct tc956x_chip *tc956x_find_chip(pci_dev *pci)
{
	struct tc956x_chip *chip;

	for (chip = tc956x_chips; chip; chip = chip->next) {
		if (chip->retired || chip->bus != pci->bus || chip->slot != PCI_SLOT(pci->devfn))
			continue;
		tc956x_retire_secondary(chip);
		if (!chip->functions[1] && tc956x_generic_done(chip->functions[0])) {
			chip->functions[0]->state = TC956X_RETIRED;
			chip->retired = true;
			continue;
		}
		return chip;
	}
	return NULL;
}

static int tc956x_check_bar(pci_dev *pci, unsigned int bar, uint64_t minimum, uint8_t **base,
		     size_t *length)
{
	const struct pci_resource *resource = &pci->resource[bar];
	uint64_t size = pci_resource_len(pci, bar);

	if (!resource->assigned || !(resource->flags & PCI_RESOURCE_MEM) ||
	    (resource->flags & PCI_RESOURCE_IO) || size < minimum || size > SIZE_MAX ||
	    size > UINT32_MAX || !pci_iomap(pci, bar))
		return ENODEV;
	*base = pci_iomap(pci, bar);
	if ((uintptr_t)*base & 3U)
		return EINVAL;
	*length = (size_t)size;
	return 0;
}

static int tc956x_clock_set(struct tc956x_chip *chip, bool reset, bool reg0, bool set, uint8_t bit)
{
	uint32_t offset, mask, value;
	int r;

	if (bit >= 32 || !chip->reset_clock)
		return EINVAL;
	offset = reset ? (reg0 ? TC956X_RSTCTRL0 : TC956X_RSTCTRL1) :
		(reg0 ? TC956X_CLKCTRL0 : TC956X_CLKCTRL1);
	mask = BIT(bit);
	r = regmap_update_bits(chip->reset_clock, offset, mask, set ? mask : 0);
	if (!r)
		r = regmap_read(chip->reset_clock, offset, &value);
	if (!r && (value & mask) != (set ? mask : 0))
		r = EIO;
	return r;
}

static const struct {
	bool reset;
	uint8_t bit;
} chip_quiet_steps[] = {
	{true, 0}, {true, 1}, {true, 4}, {true, 16},
	{false, 0}, {false, 13}, {false, 24}, {false, 25},
	{false, 26}, {false, 4}, {false, 16},
	{true, TC956X_RESET_MSIGEN}, {false, TC956X_CLOCK_MSIGEN},
};

static int tc956x_chip_quiet(struct tc956x_chip *chip, unsigned int *progress)
{
	int r;

	while (*progress < ARRAY_SIZE(chip_quiet_steps)) {
		bool reset = chip_quiet_steps[*progress].reset;

		r = tc956x_clock_set(chip, reset, true, reset, chip_quiet_steps[*progress].bit);
		if (r)
			return r;
		(*progress)++;
	}
	chip->msigen_live = false;
	return 0;
}

static int tc956x_tamap_write(struct tc956x_chip *chip, unsigned int entry, uint32_t offset,
		       uint32_t value)
{
	uint8_t *address = chip->bridge + TC956X_TAMAP + entry * TC956X_TAMAP_STRIDE + offset;

	mmio_write32(address, value);
	return mmio_read32(address) == value ? 0 : EIO;
}

static int tc956x_tamap_disable(struct tc956x_chip *chip)
{
	unsigned int i;

	for (i = 0; i < TC956X_TAMAP_COUNT; i++) {
		uint8_t *address = chip->bridge + TC956X_TAMAP + i * TC956X_TAMAP_STRIDE;
		uint32_t value = mmio_read32(address) & ~TC956X_ATR_IMPL;
		int r = tc956x_tamap_write(chip, i, 0, value);

		if (r)
			return r;
	}
	chip->tamap_dirty = false;
	return 0;
}

static int tc956x_tamap_configure(struct tc956x_chip *chip)
{
	int r;

	chip->tamap_dirty = true;
	r = tc956x_tamap_disable(chip);
	if (r)
		return r;
	chip->tamap_dirty = true;
	for (unsigned int i = 0; i < TC956X_TAMAP_COUNT; i++) {
		uint32_t high = i ? 0 : (uint32_t)(TC956X_SLV00_SRC_ADDR >> 32);

		r = tc956x_tamap_write(chip, i, 0, i ? 0 : TC956X_TAMAP_SIZE << 1);
		if (!r)
			r = tc956x_tamap_write(chip, i, 4, high);
		if (!r)
			r = tc956x_tamap_write(chip, i, 8, 0);
		if (!r)
			r = tc956x_tamap_write(chip, i, 12, 0);
		if (!r)
			r = tc956x_tamap_write(chip, i, 16, 0);
		if (r)
			return r;
	}
	return tc956x_tamap_write(chip, 0, 0, (TC956X_TAMAP_SIZE << 1) | TC956X_ATR_IMPL);
}

/* The next OS's driver starts from the chip's power-on clocks and resets. */
static int tc956x_chip_power_on_state(struct tc956x_chip *chip)
{
	int r = regmap_write(chip->reset_clock, TC956X_CLKCTRL0, TC956X_CLKCTRL0_POWER_ON);

	if (!r)
		r = regmap_write(chip->reset_clock, TC956X_CLKCTRL1, TC956X_CLKCTRL1_POWER_ON);
	if (!r)
		r = regmap_write(chip->reset_clock, TC956X_RSTCTRL0, TC956X_RSTCTRL0_POWER_ON);
	if (!r)
		r = regmap_write(chip->reset_clock, TC956X_RSTCTRL1, TC956X_RSTCTRL1_POWER_ON);
	if (!r) {
		chip->common_dirty = false;
		chip->msigen_live = false;
	}
	return r;
}

static int tc956x_chip_initialize(struct tc956x_function *function)
{
	struct tc956x_chip *chip = function->chip;
	uint32_t revision, bus, mode;
	int r;

	chip->reset_clock = function->resources.sfr;
	chip->common_dirty = true;
	r = tc956x_chip_quiet(chip, &chip->init_step);
	if (!r)
		r = regmap_read(chip->reset_clock, TC956X_NCID, &revision);
	if (!r)
		r = regmap_read(chip->reset_clock, TC956X_NBUSCTRL, &bus);
	if (!r)
		r = regmap_read(chip->reset_clock, TC956X_NMODESTS, &mode);
	if (!r)
		r = tc956x_tamap_configure(chip);
	if (!r)
		r = tc956x_clock_set(chip, false, true, true, TC956X_CLOCK_MSIGEN);
	if (!r)
		r = tc956x_clock_set(chip, true, true, false, TC956X_RESET_MSIGEN);
	if (r)
		return r;
	chip->msigen_live = true;
	function->resources.rev_id = revision & 0xff;
	dev_info(function->dev, "revision %#x, AXI %u MHz, upstream x%u",
		 function->resources.rev_id, bus & BIT(16) ? 125 : 250, mode & BIT(10) ? 2 : 4);
	return 0;
}

static int tc956x_msigen_quiet(struct tc956x_function *function, unsigned int *progress)
{
	regmap *map = function->resources.sfr;
	uint32_t base = function->resources.msigen_offset, value;
	int r;

	if (!*progress) {
		r = regmap_write(map, base + TC956X_MSI_OUT_EN, 0);
		if (!r)
			r = regmap_read(map, base + TC956X_MSI_OUT_EN, &value);
		if (!r && value)
			r = EIO;
		if (r)
			return r;
		(*progress)++;
	}
	if (*progress == 1) {
		r = regmap_write(map, base + TC956X_MSI_MASK_SET, UINT32_MAX);
		if (r)
			return r;
		(*progress)++;
	}
	return 0;
}

static int tc956x_drain_secondary(struct tc956x_chip *chip)
{
	struct tc956x_function *secondary;
	int r = 0;

	spinlock_lock(&tc956x_lock);
	chip->draining = true;
	tc956x_retire_secondary(chip);
	secondary = chip->functions[1];
	spinlock_unlock(&tc956x_lock);
	if (secondary) {
		r = driver_call_remove(secondary->dev);
		spinlock_lock(&tc956x_lock);
		tc956x_retire_secondary(chip);
		if (!r && chip->functions[1])
			r = EBUSY;
		spinlock_unlock(&tc956x_lock);
	}
	return r;
}

static int tc956x_release(struct tc956x_function *function)
{
	struct tc956x_chip *chip = function->chip;
	pci_dev *pci = function->pci;
	device *dma = function->resources.dma_dev;
	bool busy;
	int r;

	spinlock_lock(&tc956x_lock);
	function->state = TC956X_DRAINING;
	busy = function->users || function->child_users;
	spinlock_unlock(&tc956x_lock);
	if (busy)
		return EBUSY;
	if (!function->resources.mac_id) {
		r = tc956x_drain_secondary(chip);
		if (r)
			return r;
	}
	if (dma_device_has_mappings(dma))
		return EBUSY;
	if (function->msigen_owned) {
		r = tc956x_msigen_remove(function);
		if (!r)
			r = tc956x_msigen_quiet(function, &function->msigen_cleanup_step);
		if (r)
			return r;
		function->msigen_owned = false;
	}
	if (function->command_owned) {
		r = pci_clear_master_checked(pci);
		if (r)
			return r;
	}
	if (function->msi_owned) {
		r = pci_free_irq_vectors_checked(pci);
		if (r)
			return r;
		function->msi_owned = false;
	}
	if (!function->resources.mac_id) {
		if (chip->tamap_dirty) {
			r = tc956x_tamap_disable(chip);
			if (r)
				return r;
		}
		if (chip->common_dirty) {
			r = tc956x_chip_quiet(chip, &chip->shutdown_step);
			if (r)
				return r;
			chip->common_dirty = false;
		}
	}
	if (function->resources.sfr) {
		r = regmap_exit(function->resources.sfr);
		if (r)
			return r;
		function->resources.sfr = NULL;
		if (!function->resources.mac_id)
			chip->reset_clock = NULL;
	}
	if (function->command_owned) {
		r = pci_disable_device_checked(pci);
		if (r)
			return r;
		function->command_owned = false;
	}
	if (function->dma_mask_owned) {
		dma->dma_mask = function->old_dma_mask;
		dma->coherent_dma_mask = function->old_coherent_mask;
		function->dma_mask_owned = false;
	}
	function->state = TC956X_REMOVED;
	return 0;
}

static int tc956x_gpio_node(device *dev, int *result)
{
	void *tree = of_node_get_fdt(&dev->of);
	const fdt32_t *cells;
	int node, length;

	if (!tree)
		return ENOENT;
	node = of_subnode_offset(tree, dev->of.node, "gpio");
	if (node < 0)
		node = dev->of.node;
	else if (!fdt_is_enabled(tree, node))
		return ENOENT;
	if (!fdt_getprop(tree, node, "gpio-controller", NULL))
		return ENOENT;
	cells = fdt_getprop(tree, node, "#gpio-cells", &length);
	if (!cells || length != sizeof(*cells) || fdt32_to_cpu(*cells) != 2)
		return EINVAL;
	*result = node;
	return 0;
}

static int tc956x_acquire(struct tc956x_function *function)
{
	struct tc956x_chip *chip = function->chip;
	pci_dev *pci = function->pci;
	device *dev = function->dev, *dma = pci_function_dma_device(function->owner);
	uint8_t *bridge;
	size_t length;
	void *tree;
	struct tc956x_gpio_data data;
	unsigned int progress = 0;
	int node, irq, r;
	regmap_config config = {.reg_bits = 32, .val_bits = 32, .reg_stride = 4};

	if (!dma || dma != pci_dma_device(pci) || dma_device_has_mappings(dma))
		return EBUSY;
	tree = of_node_get_fdt(&dma->of);
	if (tree && (fdt_getprop(tree, dma->of.node, "iommu-map", NULL) ||
		     fdt_getprop(tree, dma->of.node, "iommus", NULL)) &&
	    !iommu_device_is_attached(dma))
		return EPROBE_DEFER;
	function->resources.dma_dev = dma;
	function->old_dma_mask = dma->dma_mask;
	function->old_coherent_mask = dma->coherent_dma_mask;
	function->dma_mask_owned = true;
	r = dma_set_mask_and_coherent(dma, TC956X_DMA_MASK);
	if (r)
		return r;
	r = pci_read_config_word(pci, PCI_COMMAND, &function->old_command);
	if (r)
		return r;
	function->command_owned = true;
	r = pci_clear_master_checked(pci);
	if (!r)
		r = pci_enable_device(pci);
	if (r)
		return r;
	r = tc956x_check_bar(pci, TC956X_BAR_SFR, TC956X_SFR_MIN_SIZE,
		      &function->sfr_base, &function->resources.sfr_size);
	if (r)
		return r;
	if (!function->resources.mac_id) {
		r = tc956x_check_bar(pci, TC956X_BAR_BRIDGE, TC956X_BRIDGE_MIN_SIZE,
				     &bridge, &length);
		if (r)
			return r;
		chip->bridge = bridge;
	}
	config.max_register = function->resources.sfr_size - sizeof(uint32_t);
	function->resources.sfr = regmap_init_mmio(dev, function->sfr_base,
						 function->resources.sfr_size, &config);
	if (!function->resources.sfr)
		return errno ? errno : ENOMEM;
	if (!function->resources.mac_id) {
		r = tc956x_chip_initialize(function);
		if (r)
			return r;
	} else {
		function->resources.rev_id = chip->functions[0]->resources.rev_id;
	}
	function->msigen_owned = true;
	r = tc956x_msigen_quiet(function, &progress);
	if (r)
		return r;
	function->msi_owned = true;
	r = pci_alloc_msi_aligned_checked(pci, 32);
	if (r)
		return r;
	if (pci->irq_mode != PCI_IRQ_MSI || pci->msi_vectors != 1 || pci->msi_pending)
		return EIO;
	irq = pci_irq_vector(pci, 0);
	if (irq < 0)
		return -irq;
	function->resources.msigen_irq = (unsigned int)irq;
	function->resources.msigen_nvec = 1;
	r = tc956x_msigen_initialize(function);
	if (!r)
		r = pci_set_master_checked(pci);
	if (r)
		return r;
	if (!function->resources.mac_id) {
		r = tc956x_gpio_node(dev, &node);
		if (r && r != ENOENT)
			return r;
		if (!r) {
			data = (struct tc956x_gpio_data) {
				.map = function->resources.sfr,
				.tree = of_node_get_fdt(&dev->of),
				.node = node,
			};
			r = pci_function_child_publish(function->owner, &tc956x_gpio_driver,
						       &data, sizeof(data), &function->gpio_child);
			if (r)
				return r;
		}
	}
	if (of_read_bool(&dev->of, "phy-mode") ||
	    of_read_bool(&dev->of, "phy-connection-type"))
		return pci_function_child_publish(function->owner, &tc956x_mac_driver,
						  NULL, 0, &function->mac_child);
	return 0;
}

static int tc956x_probe(device *dev)
{
	struct tc956x_device_data *data = dev->data;
	struct tc956x_function *function;
	struct tc956x_chip *chip;
	pci_function_owner *owner, *primary_pin = NULL;
	pci_dev *pci;
	void *tree;
	int r;

	r = pci_function_for_callback(dev, &tc956x_function_driver, PCI_FUNCTION_OWNER, &owner);
	if (r)
		return r;
	pci = pci_function_pci_device(owner);
	if (!pci || PCI_FUNC(pci->devfn) > 1)
		return ENODEV;
	tree = of_node_get_fdt(&dev->of);
	if (tree && fdt_getprop(tree, dev->of.node, "toshiba,aspm-quirk", NULL))
		return ENOTSUP;
	if (data->function && data->function->state != TC956X_RETIRED &&
	    data->function->state != TC956X_REMOVED)
		return EBUSY;
	spinlock_lock(&tc956x_lock);
	if (data->function && data->function->state == TC956X_REMOVED) {
		struct tc956x_function *old = data->function;

		if (!old->resources.mac_id) {
			tc956x_retire_secondary(old->chip);
			if (old->chip->functions[1]) {
				spinlock_unlock(&tc956x_lock);
				return EBUSY;
			}
			old->chip->retired = true;
		} else if (old->chip->functions[1] == old) {
			old->internal_lease = false;
			old->chip->functions[1] = NULL;
		}
		old->state = TC956X_RETIRED;
	}
	chip = tc956x_find_chip(pci);
	spinlock_unlock(&tc956x_lock);
	if (PCI_FUNC(pci->devfn)) {
		if (!chip || chip->draining || !chip->functions[0] ||
		    chip->functions[0]->state != TC956X_READY)
			return EPROBE_DEFER;
		r = pci_function_get_ready(chip->functions[0]->dev, &tc956x_function_driver,
					   PCI_FUNCTION_OWNER, &primary_pin);
		if (r)
			return r;
		if (chip->functions[1]) {
			pci_function_put(primary_pin);
			return EBUSY;
		}
	} else {
		if (chip)
			return EBUSY;
		chip = zalloc(sizeof(*chip));
		if (!chip)
			return ENOMEM;
		chip->bus = pci->bus;
		chip->slot = PCI_SLOT(pci->devfn);
	}
	function = zalloc(sizeof(*function));
	if (!function) {
		if (primary_pin)
			pci_function_put(primary_pin);
		else
			free(chip);
		return ENOMEM;
	}
	function->owner = owner;
	function->pci = pci;
	function->dev = dev;
	function->chip = chip;
	function->resources.mac_id = PCI_FUNC(pci->devfn);
	function->resources.msigen_offset = TC956X_MSIGEN(function->resources.mac_id);
	function->resources.emac_offset = TC956X_EMAC(function->resources.mac_id);
	function->resources.emac_ctl_offset = TC956X_EMAC_CTL(function->resources.mac_id);
	function->internal_lease = primary_pin != NULL;
	spinlock_lock(&tc956x_lock);
	if (!primary_pin) {
		chip->next = tc956x_chips;
		tc956x_chips = chip;
	}
	chip->functions[function->resources.mac_id] = function;
	function->next = tc956x_functions;
	tc956x_functions = function;
	data->function = function;
	spinlock_unlock(&tc956x_lock);
	r = tc956x_acquire(function);
	if (r) {
		int cleanup = tc956x_release(function);

		if (cleanup) {
			dev->remove_pending = true;
			dev->remove_detach_only = false;
			r = cleanup;
		}
	} else {
		spinlock_lock(&tc956x_lock);
		function->state = TC956X_READY;
		spinlock_unlock(&tc956x_lock);
	}
	if (primary_pin)
		pci_function_put(primary_pin);
	return r;
}

static int tc956x_remove(device *dev)
{
	struct tc956x_device_data *data = dev->data;

	return data && data->function ? tc956x_release(data->function) : 0;
}

static const driver tc956x_owner_driver = {
	.id = "tc956x-function",
	.name = "TC956X embedded PCI function",
	.type = DRIVER_GENERIC,
	.data_size = sizeof(struct tc956x_device_data),
	.probe = tc956x_probe,
	.remove = tc956x_remove,
};

static const struct pci_device_id tc956x_ids[] = {
	{.vendor = 0x1179, .device = 0x0220, .subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID},
	{0},
};

static int tc956x_handoff_prepare(pci_dev *pci, void **prepared)
{
	struct tc956x_function *function;

	spinlock_lock(&tc956x_lock);
	for (function = tc956x_functions; function; function = function->next)
		if (function->pci == pci && function->state == TC956X_READY)
			break;
	spinlock_unlock(&tc956x_lock);
	*prepared = function;
	return 0;
}

static int tc956x_handoff_drain(pci_dev *pci, void *prepared)
{
	(void)pci;
	(void)prepared;
	return 0;
}

static void tc956x_handoff_keep(pci_dev *pci, void *prepared)
{
	(void)pci;
	(void)prepared;
}

/*
 * This driver gates the MCU and Ethernet clocks it does not use, a state
 * the next OS's driver does not start from. Once the interrupt generator is
 * silent, the primary function puts the chip's clocks and resets in their
 * power-on state, which a bus reset does not, then resets both functions
 * through the bus above them.
 */
static int tc956x_handoff_stop(pci_dev *pci, void *prepared)
{
	struct tc956x_function *function = prepared;
	unsigned int progress = 0;
	int r;

	if (!function)
		return 0;
	if (function->msigen_owned) {
		r = tc956x_msigen_quiet(function, &progress);
		if (r)
			return r;
	}
	if (function->resources.mac_id)
		return 0;
	r = tc956x_chip_power_on_state(function->chip);
	return r ? r : pci_handoff_reset_bus(pci->bus->self);
}

static const pci_handoff_ops tc956x_handoff_ops = {
	.prepare = tc956x_handoff_prepare,
	.drain = tc956x_handoff_drain,
	.rollback = tc956x_handoff_keep,
	.release = tc956x_handoff_keep,
	.stop = tc956x_handoff_stop,
};

const pci_function_driver tc956x_function_driver = {
	.owner_driver = &tc956x_owner_driver,
	.id_table = tc956x_ids,
	.handoff = &tc956x_handoff_ops,
};

int tc956x_function_get_ready(device *dev, tc956x_function **out)
{
	struct tc956x_function *function;
	pci_function_owner *owner, *primary = NULL;
	int r;

	if (out)
		*out = NULL;
	if (!dev || !out)
		return EINVAL;
	r = pci_function_get_ready(dev, &tc956x_function_driver, PCI_FUNCTION_OWNER, &owner);
	if (r)
		return r;
	spinlock_lock(&tc956x_lock);
	function = tc956x_find_function(dev);
	if (!function || function->state != TC956X_READY || function->chip->draining ||
	    function->users == UINT_MAX) {
		r = function && function->users == UINT_MAX ? EOVERFLOW : EPROBE_DEFER;
		spinlock_unlock(&tc956x_lock);
		pci_function_put(owner);
		return r;
	}
	spinlock_unlock(&tc956x_lock);
	if (function->resources.mac_id) {
		r = pci_function_get_ready(function->chip->functions[0]->dev,
					   &tc956x_function_driver, PCI_FUNCTION_OWNER, &primary);
		if (r) {
			pci_function_put(owner);
			return r;
		}
	}
	spinlock_lock(&tc956x_lock);
	__atomic_add_fetch(&function->users, 1, __ATOMIC_RELAXED);
	*out = function;
	spinlock_unlock(&tc956x_lock);
	if (primary)
		pci_function_put(primary);
	return 0;
}

void tc956x_function_put(tc956x_function *function)
{
	if (!function)
		return;
	spinlock_lock(&tc956x_lock);
	assert(function->users);
	__atomic_sub_fetch(&function->users, 1, __ATOMIC_ACQ_REL);
	spinlock_unlock(&tc956x_lock);
	pci_function_put(function->owner);
}

int tc956x_child_acquire(device *dev, const pci_function_child_driver *driver,
			 struct tc956x_child_lease *lease)
{
	pci_function_child *child = NULL;
	pci_function_owner *owner;
	struct tc956x_function *function;
	int r;

	if (!dev || !driver || !lease)
		return EINVAL;
	if (lease->function || lease->child)
		return EBUSY;
	r = pci_function_child_for_callback(dev, driver, driver->role, &child);
	if (r)
		return r;
	if (dev->status != DEVICE_PROBING || dev->remove_pending ||
	    dev->unregistering)
		return EBUSY;
	owner = pci_function_child_parent(child);
	spinlock_lock(&tc956x_lock);
	function = tc956x_find_function(dev->parent);
	if (!function || function->owner != owner ||
	    function->state != TC956X_READY || function->chip->draining) {
		r = EPROBE_DEFER;
	} else if (function->child_users == UINT_MAX) {
		r = EOVERFLOW;
	} else {
		__atomic_add_fetch(&function->child_users, 1, __ATOMIC_RELAXED);
		lease->function = function;
		lease->child = child;
		r = 0;
	}
	spinlock_unlock(&tc956x_lock);
	return r;
}

void tc956x_child_release(struct tc956x_child_lease *lease)
{
	if (!lease)
		return;
	spinlock_lock(&tc956x_lock);
	if (lease->function) {
		assert(lease->function->child_users);
		__atomic_sub_fetch(&lease->function->child_users, 1,
				   __ATOMIC_ACQ_REL);
		lease->function = NULL;
		lease->child = NULL;
	}
	spinlock_unlock(&tc956x_lock);
}

static bool tc956x_resource_reference(const struct tc956x_function *function)
{
	return function &&
	       (__atomic_load_n(&function->users, __ATOMIC_ACQUIRE) ||
		__atomic_load_n(&function->child_users, __ATOMIC_ACQUIRE));
}

const struct tc956x_resources *tc956x_function_resources(const tc956x_function *function)
{
	return tc956x_resource_reference(function) ? &function->resources :
						     NULL;
}

int tc956x_sfr_window(const tc956x_function *function, uint32_t offset,
		       size_t length, void **out)
{
	if (out)
		*out = NULL;
	if (!out || !length || !tc956x_resource_reference(function))
		return EINVAL;
	if (offset > function->resources.sfr_size || length > function->resources.sfr_size - offset)
		return ERANGE;
	*out = function->sfr_base + offset;
	return 0;
}

int tc956x_reset_clock_set(tc956x_function *function, bool reset,
			    bool reg0, bool set, uint8_t bit)
{
	if (!tc956x_resource_reference(function))
		return EINVAL;
	return tc956x_clock_set(function->chip, reset, reg0, set, bit);
}

int tc956x_irq_status(const tc956x_function *function)
{
	if (!tc956x_resource_reference(function))
		return EINVAL;
	return __atomic_load_n(&function->msigen.error, __ATOMIC_ACQUIRE);
}

static void tc956x_register(void)
{
	(void)pci_function_driver_register(&tc956x_function_driver);
}
KERNEL_CONSTRUCTOR(tc956x_register);
