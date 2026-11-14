// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 by RISCstar Solutions Corporation. All rights reserved.
 * Adapted from Linux gpio-tc956x to native typed PCI children and gpio-regmap.
 */
#include <defines.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdbool.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <kernel/core/driver.h>
#include <kernel/pci/tc956x.h>
#include <kernel/connections/gpio-regmap.h>

#define TC956X_GPIO_COUNT 37
#define TC956X_GPIO_BITS (sizeof(unsigned long) * CHAR_BIT)
#define TC956X_GPIO_WORDS ((TC956X_GPIO_COUNT + TC956X_GPIO_BITS - 1) / TC956X_GPIO_BITS)

static void tc956x_gpio_bit(unsigned long *map, unsigned int offset, bool set)
{
	unsigned long bit = 1UL << (offset % TC956X_GPIO_BITS);

	if (set)
		map[offset / TC956X_GPIO_BITS] |= bit;
	else
		map[offset / TC956X_GPIO_BITS] &= ~bit;
}

static int tc956x_gpio_check(device *dev, struct tc956x_gpio_data **out)
{
	pci_function_child *child = NULL;
	pci_function_owner *owner;
	struct tc956x_gpio_data *data;
	pci_dev *pci;
	of_node node;
	int size, r;
	const fdt32_t *cells;

	r = pci_function_child_for_callback(dev, &tc956x_gpio_driver,
					    PCI_FUNCTION_GPIO, &child);
	if (r)
		return r;
	owner = pci_function_child_parent(child);
	pci = pci_function_pci_device(owner);
	data = dev->data;
	if (!pci || PCI_FUNC(pci->devfn) || !data || !data->map ||
	    !data->tree || data->node < 0 || of_node_get_fdt(&dev->of) ||
	    pci->function_of_state != PCI_FUNCTION_OF_AVAILABLE ||
	    data->tree != pci->function_of_fdt ||
	    (data->node != pci->function_of_node &&
	     of_parent_offset(data->tree, data->node) != pci->function_of_node))
		return EINVAL;
	node = (of_node) {.fdt = &data->tree, .node = data->node};
	cells = fdt_getprop(data->tree, data->node, "#gpio-cells", &size);
	if (!of_is_enabled(&node) ||
	    !fdt_getprop(data->tree, data->node, "gpio-controller", NULL) ||
	    !cells || size != sizeof(*cells) || fdt32_to_cpu(*cells) != 2)
		return EINVAL;
	*out = data;
	return 0;
}

static int tc956x_gpio_probe(device *dev)
{
	unsigned long valid[TC956X_GPIO_WORDS] = {0};
	unsigned long fixed[TC956X_GPIO_WORDS] = {0};
	unsigned long output[TC956X_GPIO_WORDS] = {0};
	const unsigned int reserved[] = {2, 3, 20, 21};
	const unsigned int inputs[] = {22, 23, 24, 27, 28, 31, 34};
	struct tc956x_gpio_data *data = NULL;
	struct gpio_regmap_config config = {
		.dev = dev, .ngpio = TC956X_GPIO_COUNT,
		.ngpio_per_reg = 32, .reg_stride = 4,
		.reg_dat_base = TC956X_GPIO_BASE,
		.reg_dir_in_base = TC956X_GPIO_BASE + 8,
		.reg_set_base = TC956X_GPIO_BASE + 16,
		.valid_mask = valid, .fixed_direction_mask = fixed,
		.fixed_direction_output = output, .of_node_valid = true,
	};
	int r = tc956x_gpio_check(dev, &data);

	if (r)
		return r;
	if (data->gpio || data->lease.function)
		return EBUSY;
	r = tc956x_child_acquire(dev, &tc956x_gpio_driver, &data->lease);
	if (r)
		return r;
	if (tc956x_function_resources(data->lease.function)->sfr != data->map) {
		tc956x_child_release(&data->lease);
		return EINVAL;
	}
	for (unsigned int i = 0; i < TC956X_GPIO_COUNT; i++)
		tc956x_gpio_bit(valid, i, true);
	/* Reset GPIOs 2 and 3 remain owned by the pre-scan power controller. */
	for (unsigned int i = 0; i < ARRAY_SIZE(reserved); i++)
		tc956x_gpio_bit(valid, reserved[i], false);
	for (unsigned int i = 0; i < ARRAY_SIZE(inputs); i++)
		tc956x_gpio_bit(fixed, inputs[i], true);
	config.map = data->map;
	config.of_fdt = data->tree;
	config.of_node = data->node;
	r = gpio_regmap_prepare(&config, &data->gpio);
	if (!r)
		r = gpio_regmap_publish(data->gpio);
	if (r && data->gpio)
		dev->remove_pending = true;
	else if (r)
		tc956x_child_release(&data->lease);
	return r;
}

static int tc956x_gpio_remove(device *dev)
{
	struct tc956x_gpio_data *data = dev->data;
	pci_function_child *child = NULL;
	int r;

	r = pci_function_child_for_callback(dev, &tc956x_gpio_driver,
					    PCI_FUNCTION_GPIO, &child);
	if (r || !data)
		return r ? r : EINVAL;
	if (!data->gpio) {
		tc956x_child_release(&data->lease);
		return 0;
	}
	r = gpio_regmap_unpublish(data->gpio);
	if (!r)
		r = gpio_regmap_unregister(data->gpio);
	if (!r) {
		data->gpio = NULL;
		tc956x_child_release(&data->lease);
	}
	return r;
}

static const driver tc956x_gpio_child_driver = {
	.id = "tc956x-gpio", .name = "Toshiba TC956x GPIO",
	.type = DRIVER_GENERIC, .data_size = sizeof(struct tc956x_gpio_data),
	.probe = tc956x_gpio_probe, .remove = tc956x_gpio_remove,
};

const pci_function_child_driver tc956x_gpio_driver = {
	.child_driver = &tc956x_gpio_child_driver, .role = PCI_FUNCTION_GPIO,
};
