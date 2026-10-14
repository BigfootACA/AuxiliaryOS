/* SPDX-License-Identifier: GPL-2.0-only */
/* Derived from Linux GPIO regmap interfaces, Copyright 2020 Michael Walle. */
#ifndef KERNEL_CONNECTIONS_GPIO_REGMAP_H
#define KERNEL_CONNECTIONS_GPIO_REGMAP_H

#include <stdint.h>
#include <stdbool.h>
#include <kernel/connections/gpio.h>

struct device;
struct regmap;
typedef struct gpio_regmap gpio_regmap;

#define GPIO_REGMAP_ADDR_ZERO UINT32_MAX
#define GPIO_REGMAP_ADDR(addr) ((addr) ?: GPIO_REGMAP_ADDR_ZERO)

/* Register zero uses ADDR_ZERO; a plain zero means the register is absent. */
struct gpio_regmap_config {
	struct device *dev;
	struct regmap *map;
	const char *label;
	unsigned int ngpio, ngpio_per_reg, reg_stride;
	uint32_t reg_dat_base, reg_set_base, reg_clr_base;
	uint32_t reg_dir_in_base, reg_dir_out_base;
	const unsigned long *valid_mask;
	const unsigned long *fixed_direction_mask;
	const unsigned long *fixed_direction_output;
	int (*reg_mask_xlate)(gpio_regmap *gpio, uint32_t base, unsigned int offset,
			      uint32_t *reg, uint32_t *mask);
	void *drvdata;
	void *of_fdt;
	int of_node;
	bool of_node_valid;
};

/* Map and its owner must remain alive until checked unregister succeeds. */
int gpio_regmap_prepare(const struct gpio_regmap_config *config, gpio_regmap **out);
int gpio_regmap_publish(gpio_regmap *gpio);
int gpio_regmap_unpublish(gpio_regmap *gpio);
/* On error the handle and borrowed map remain intact for the same-pointer retry. */
int gpio_regmap_unregister(gpio_regmap *gpio);
gpio_chip *gpio_regmap_get_chip(gpio_regmap *gpio);
void *gpio_regmap_get_drvdata(gpio_regmap *gpio);

#endif
