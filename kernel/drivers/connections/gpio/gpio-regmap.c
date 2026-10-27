// SPDX-License-Identifier: GPL-2.0-only
/*
 * Regmap based generic GPIO driver.
 * Copyright 2020 Michael Walle <michael@walle.cc>
 * Adapted to checked staged GPIO ownership and native regmap interfaces.
 */
#include <defines.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/driver.h>
#include <kernel/task/task.h>
#include <kernel/task/sync.h>
#include <kernel/core/regmap.h>
#include <kernel/connections/gpio-regmap.h>
#include "gpio-internal.h"

struct gpio_regmap {
	struct gpio_regmap_config config;
	gpio_chip chip;
	unsigned long *bitmaps;
	unsigned long *valid, *fixed, *output;
};

#define GPIO_REGMAP_BITS (sizeof(unsigned long) * CHAR_BIT)

static bool gpio_regmap_test(const unsigned long *bitmap, unsigned int offset)
{
	return !!(bitmap[offset / GPIO_REGMAP_BITS] & (1UL << (offset % GPIO_REGMAP_BITS)));
}

static int gpio_regmap_error(int r)
{
	return r == INT_MIN ? EIO : r < 0 ? -r : r;
}

static uint32_t gpio_regmap_addr(uint32_t address)
{
	return address == GPIO_REGMAP_ADDR_ZERO ? 0 : address;
}

static int gpio_regmap_valid(gpio_regmap *gpio, unsigned int offset)
{
	return offset < gpio->chip.ngpio && gpio_regmap_test(gpio->valid, offset) ? 0 : EINVAL;
}

static int gpio_regmap_xlate(gpio_regmap *gpio, uint32_t base, unsigned int offset,
			     uint32_t *reg, uint32_t *mask)
{
	struct gpio_regmap_config *config = &gpio->config;
	uint64_t address;
	int r;

	base = gpio_regmap_addr(base);
	if (config->reg_mask_xlate) {
		r = config->reg_mask_xlate(gpio, base, offset, reg, mask);
		if (r)
			return gpio_regmap_error(r);
	} else {
		address = (uint64_t)(offset / config->ngpio_per_reg) * config->reg_stride + base;
		if (address > UINT32_MAX)
			return EOVERFLOW;
		*reg = address;
		*mask = 1U << (offset % config->ngpio_per_reg);
	}
	if (!*mask || (config->map->config.val_bits < 32 &&
		       *mask >= (1U << config->map->config.val_bits)))
		return EINVAL;
	return 0;
}

static int gpio_regmap_request(gpio_chip *chip, unsigned int offset)
{
	return gpio_regmap_valid(gpiochip_get_data(chip), offset);
}

static int gpio_regmap_get(gpio_chip *chip, unsigned int offset)
{
	gpio_regmap *gpio = gpiochip_get_data(chip);
	uint32_t reg, mask, value, base;
	int r = gpio_regmap_valid(gpio, offset);

	if (r)
		return r;
	base = gpio->config.reg_dat_base ? gpio->config.reg_dat_base : gpio->config.reg_set_base;
	r = gpio_regmap_xlate(gpio, base, offset, &reg, &mask);
	if (!r)
		r = regmap_read(gpio->config.map, reg, &value);
	return r ? gpio_regmap_error(r) : !!(value & mask);
}

static int gpio_regmap_set(gpio_chip *chip, unsigned int offset, bool value)
{
	gpio_regmap *gpio = gpiochip_get_data(chip);
	uint32_t reg, mask, base = gpio->config.reg_set_base;
	int r = gpio_regmap_valid(gpio, offset);

	if (r)
		return r;
	if (!base || (gpio_regmap_test(gpio->fixed, offset) &&
		      !gpio_regmap_test(gpio->output, offset)))
		return EINVAL;
	if (gpio->config.reg_clr_base && !value)
		base = gpio->config.reg_clr_base;
	r = gpio_regmap_xlate(gpio, base, offset, &reg, &mask);
	if (r)
		return r;
	if (gpio->config.reg_clr_base)
		r = regmap_write(gpio->config.map, reg, mask);
	else if (gpio->config.reg_dat_base == gpio->config.reg_set_base)
		r = regmap_write_bits(gpio->config.map, reg, mask, value ? mask : 0);
	else
		r = regmap_update_bits(gpio->config.map, reg, mask, value ? mask : 0);
	return gpio_regmap_error(r);
}

static int gpio_regmap_can_direction(gpio_regmap *gpio, unsigned int offset, bool output)
{
	int r = gpio_regmap_valid(gpio, offset);

	if (r)
		return r;
	if (gpio_regmap_test(gpio->fixed, offset))
		return gpio_regmap_test(gpio->output, offset) == output ? 0 : EINVAL;
	if (!gpio->config.reg_set_base)
		return output ? EINVAL : 0;
	if (!gpio->config.reg_dat_base)
		return output ? 0 : EINVAL;
	return gpio->config.reg_dir_in_base || gpio->config.reg_dir_out_base ? 0 : ENOTSUP;
}

static int gpio_regmap_direction(gpio_regmap *gpio, unsigned int offset, bool output)
{
	uint32_t reg, mask, value;
	bool inverse = !gpio->config.reg_dir_out_base;
	uint32_t base = inverse ? gpio->config.reg_dir_in_base : gpio->config.reg_dir_out_base;
	int r = gpio_regmap_can_direction(gpio, offset, output);

	if (r || gpio_regmap_test(gpio->fixed, offset) || !base)
		return r;
	r = gpio_regmap_xlate(gpio, base, offset, &reg, &mask);
	if (r)
		return r;
	value = output != inverse ? mask : 0;
	return gpio_regmap_error(regmap_update_bits(gpio->config.map, reg, mask, value));
}

static int gpio_regmap_input(gpio_chip *chip, unsigned int offset)
{
	return gpio_regmap_direction(gpiochip_get_data(chip), offset, false);
}

static int gpio_regmap_output(gpio_chip *chip, unsigned int offset, bool value)
{
	gpio_regmap *gpio = gpiochip_get_data(chip);
	int r = gpio_regmap_can_direction(gpio, offset, true);

	if (!r)
		r = gpio_regmap_set(chip, offset, value);
	if (!r)
		r = gpio_regmap_direction(gpio, offset, true);
	return r;
}

static int gpio_regmap_get_direction(gpio_chip *chip, unsigned int offset)
{
	gpio_regmap *gpio = gpiochip_get_data(chip);
	uint32_t reg, mask, value, base;
	bool inverse = !gpio->config.reg_dir_out_base;
	int r = gpio_regmap_valid(gpio, offset);

	if (r)
		return r;
	if (gpio_regmap_test(gpio->fixed, offset))
		return gpio_regmap_test(gpio->output, offset) ?
			GPIO_DIRECTION_OUTPUT : GPIO_DIRECTION_INPUT;
	if (!gpio->config.reg_set_base)
		return GPIO_DIRECTION_INPUT;
	if (!gpio->config.reg_dat_base)
		return GPIO_DIRECTION_OUTPUT;
	base = inverse ? gpio->config.reg_dir_in_base : gpio->config.reg_dir_out_base;
	if (!base)
		return ENOTSUP;
	r = gpio_regmap_xlate(gpio, base, offset, &reg, &mask);
	if (!r)
		r = regmap_read(gpio->config.map, reg, &value);
	if (r)
		return gpio_regmap_error(r);
	return (!!(value & mask) != inverse) ? GPIO_DIRECTION_OUTPUT : GPIO_DIRECTION_INPUT;
}

static const gpio_ops gpio_regmap_ops = {
	.request = gpio_regmap_request,
	.get = gpio_regmap_get,
	.set = gpio_regmap_set,
	.get_direction = gpio_regmap_get_direction,
	.direction_input = gpio_regmap_input,
	.direction_output = gpio_regmap_output,
};

static int gpio_regmap_config_valid(const struct gpio_regmap_config *config)
{
	size_t line_states;

	if (!config || !config->dev || !config->map || !config->map->registered ||
	    !config->ngpio || config->ngpio > INT_MAX)
		return EINVAL;
	line_states = (size_t)config->ngpio;
	if (line_states > SIZE_MAX / sizeof(struct gpio_line_state))
		return EINVAL;
	if (
	    (!config->reg_dat_base && !config->reg_set_base) ||
	    (config->reg_clr_base && !config->reg_set_base) ||
	    (config->reg_dir_in_base && config->reg_dir_out_base) ||
	    ((config->reg_dir_in_base || config->reg_dir_out_base) &&
	     (!config->reg_dat_base || !config->reg_set_base)) ||
	    (config->fixed_direction_mask && !config->fixed_direction_output))
		return EINVAL;
	if (!config->reg_mask_xlate) {
		unsigned int per_reg = config->ngpio_per_reg ?
			config->ngpio_per_reg : config->ngpio;
		uint32_t bases[] = {config->reg_dat_base, config->reg_set_base,
			config->reg_clr_base, config->reg_dir_in_base, config->reg_dir_out_base};
		uint64_t stride = config->reg_stride ? config->reg_stride : 1;
		uint64_t offset = (uint64_t)((config->ngpio - 1) / per_reg) * stride;

		if (per_reg > config->map->config.val_bits)
			return EINVAL;
		for (unsigned int i = 0; i < ARRAY_SIZE(bases); i++) {
			uint64_t base = gpio_regmap_addr(bases[i]);

			if (!bases[i])
				continue;
			if (offset > UINT32_MAX - base ||
			    base + offset > config->map->config.max_register ||
			    base % config->map->config.reg_stride ||
			    (offset && stride % config->map->config.reg_stride))
				return EINVAL;
		}
	}
	return 0;
}

int gpio_regmap_prepare(const struct gpio_regmap_config *config, gpio_regmap **out)
{
	gpio_regmap *gpio;
	size_t words;
	int r;

	if (!out)
		return EINVAL;
	*out = NULL;
	r = gpio_regmap_config_valid(config);
	if (r)
		return r;
	words = (config->ngpio - 1) / GPIO_REGMAP_BITS + 1;
	if (words > SIZE_MAX / (3 * sizeof(unsigned long)))
		return EOVERFLOW;
	gpio = zalloc(sizeof(*gpio));
	if (!gpio)
		return ENOMEM;
	gpio->bitmaps = zalloc(words * 3 * sizeof(unsigned long));
	if (!gpio->bitmaps) {
		free(gpio);
		return ENOMEM;
	}
	gpio->valid = gpio->bitmaps;
	gpio->fixed = gpio->valid + words;
	gpio->output = gpio->fixed + words;
	memset(gpio->valid, 0xff, words * sizeof(unsigned long));
	if (config->valid_mask)
		memcpy(gpio->valid, config->valid_mask, words * sizeof(unsigned long));
	if (config->fixed_direction_output) {
		memcpy(gpio->output, config->fixed_direction_output, words * sizeof(unsigned long));
		if (config->fixed_direction_mask)
			memcpy(gpio->fixed, config->fixed_direction_mask,
			       words * sizeof(unsigned long));
		else
			memset(gpio->fixed, 0xff, words * sizeof(unsigned long));
	}
	for (unsigned int i = 0; i < config->ngpio; i++) {
		if (!gpio_regmap_test(gpio->valid, i) || !gpio_regmap_test(gpio->fixed, i))
			continue;
		if (gpio_regmap_test(gpio->output, i) ?
		    !config->reg_set_base : !config->reg_dat_base) {
			free(gpio->bitmaps);
			free(gpio);
			return EINVAL;
		}
	}
	gpio->config = *config;
	if (!gpio->config.ngpio_per_reg)
		gpio->config.ngpio_per_reg = config->ngpio;
	if (!gpio->config.reg_stride)
		gpio->config.reg_stride = 1;
	gpio->chip = (gpio_chip) {
		.dev = config->dev, .label = config->label ? config->label : config->dev->id,
		.driver_data = gpio, .ops = &gpio_regmap_ops, .ngpio = config->ngpio, .base = -1,
		.of_fdt = config->of_fdt, .of_node = config->of_node,
		.of_node_valid = config->of_node_valid,
	};
	r = gpiochip_prepare(&gpio->chip);
	if (r) {
		free(gpio->bitmaps);
		free(gpio);
		return r;
	}
	*out = gpio;
	return 0;
}

int gpio_regmap_publish(gpio_regmap *gpio)
{
	return gpio ? gpiochip_publish(&gpio->chip) : EINVAL;
}

int gpio_regmap_unpublish(gpio_regmap *gpio)
{
	return gpio ? gpiochip_unpublish(&gpio->chip) : EINVAL;
}

int gpio_regmap_unregister(gpio_regmap *gpio)
{
	int r;

	if (!gpio)
		return EINVAL;
	r = gpiochip_remove(&gpio->chip);
	if (r)
		return r;
	free(gpio->bitmaps);
	free(gpio);
	return 0;
}

gpio_chip *gpio_regmap_get_chip(gpio_regmap *gpio)
{
	return gpio ? &gpio->chip : NULL;
}

void *gpio_regmap_get_drvdata(gpio_regmap *gpio)
{
	return gpio ? gpio->config.drvdata : NULL;
}
