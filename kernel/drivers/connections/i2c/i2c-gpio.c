// SPDX-License-Identifier: GPL-2.0-only
/*
 * GPIO I2C adapter adapted from Linux i2c-gpio.c.
 * Copyright (C) 2007 Atmel Corporation
 */

#include <errno.h>
#include <string.h>
#include <stdio.h>
#include <libfdt.h>
#include <kernel/core/initdata.h>
#include <kernel/core/of.h>
#include <kernel/connections/gpio.h>
#include <kernel/connections/pinctrl.h>
#include <kernel/connections/i2c-algo-bit.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>

struct i2c_gpio_data {
	i2c_adapter adapter;
	struct i2c_algo_bit_data bit;
	gpio_desc *sda;
	gpio_desc *scl;
	bool sda_requested;
	bool scl_requested;
};

static int i2c_gpio_setsda(void *data, bool high)
{
	struct i2c_gpio_data *gpio = data;

	return gpiod_set_value(gpio->sda, high);
}

static int i2c_gpio_setscl(void *data, bool high)
{
	struct i2c_gpio_data *gpio = data;

	return gpiod_set_value(gpio->scl, high);
}

static int i2c_gpio_get_line(gpio_desc *line, bool *high)
{
	int r = gpiod_get_value(line);

	/* Native GPIO reads return a level or a positive errno above one. */
	if (r != 0 && r != 1)
		return r > 1 ? r : EIO;
	*high = r;
	return 0;
}

static int i2c_gpio_getsda(void *data, bool *high)
{
	struct i2c_gpio_data *gpio = data;

	return i2c_gpio_get_line(gpio->sda, high);
}

static int i2c_gpio_getscl(void *data, bool *high)
{
	struct i2c_gpio_data *gpio = data;

	return i2c_gpio_get_line(gpio->scl, high);
}

static int i2c_gpio_property(device *dev, const char *name,
			     unsigned int fallback, unsigned int *value)
{
	uint32_t parsed;
	int count = of_count_u32(&dev->of, name);
	int r;

	*value = fallback;
	if (count == -FDT_ERR_NOTFOUND)
		return 0;
	if (count != 1)
		return EINVAL;
	r = of_read_u32(&dev->of, name, &parsed);
	if (r)
		return EINVAL;
	if (parsed)
		*value = parsed;
	return 0;
}

static int i2c_gpio_request_line(device *dev, const char *name,
				 unsigned int index, bool external_open_drain,
				 gpio_desc **out, bool *requested)
{
	gpio_desc *line;
	unsigned int flags;
	char property[32];
	int r, count;

	if (snprintf(property, sizeof(property), "%s-gpios", name) >=
	    (int)sizeof(property))
		return ENAMETOOLONG;
	count = of_count_phandle_with_args(&dev->of, property, "#gpio-cells");
	if (count == 1)
		line = gpiod_get(dev, name, 0);
	else if (count == -ENOENT)
		line = gpiod_get_index(dev, NULL, index, 0);
	else
		return count < 0 ? -count : EINVAL;
	if (!line)
		return errno ? errno : EIO;
	*out = line;
	flags = gpiod_get_flags(line);
	if ((flags & GPIO_ACTIVE_LOW) ||
	    ((flags & GPIO_SINGLE_ENDED) &&
	     (flags & GPIO_OPEN_DRAIN) != GPIO_OPEN_DRAIN))
		return EINVAL;
	if (!external_open_drain)
		flags |= GPIO_OPEN_DRAIN;
	r = gpiod_request(line, dev->id);
	if (r)
		return r;
	*requested = true;
	r = gpiod_set_config(line, flags);
	if (r)
		return r;
	return gpiod_direction_output(line, true);
}

static int i2c_gpio_release(struct i2c_gpio_data *gpio)
{
	int r, first = 0;

	if (gpio->adapter.registered) {
		r = i2c_del_adapter(&gpio->adapter);
		if (r)
			return r;
	}
	if (gpio->sda_requested) {
		r = gpiod_direction_input(gpio->sda);
		if (r)
			first = r;
	}
	if (gpio->scl_requested) {
		r = gpiod_direction_input(gpio->scl);
		if (!first)
			first = r;
	}
	if (first)
		return first;
	gpiod_put(gpio->scl);
	gpiod_put(gpio->sda);
	gpio->scl = NULL;
	gpio->sda = NULL;
	gpio->scl_requested = false;
	gpio->sda_requested = false;
	return 0;
}

static int i2c_gpio_probe(device *dev)
{
	struct i2c_gpio_data *gpio = dev ? dev->data : NULL;
	bool sda_external, scl_external;
	int r, cleanup;

	if (!gpio)
		return EINVAL;
	if (of_count_u8(&dev->of, "i2c-gpio,sda-output-only") >= 0 ||
	    of_count_u8(&dev->of, "i2c-gpio,scl-output-only") >= 0 ||
	    of_count_u8(&dev->of, "i2c-gpio,sda-has-no-pullup") >= 0 ||
	    of_count_u8(&dev->of, "i2c-gpio,scl-has-no-pullup") >= 0)
		return ENOTSUP;
	r = i2c_gpio_property(dev, "i2c-gpio,delay-us", 5, &gpio->bit.udelay);
	if (r)
		return r;
	r = i2c_gpio_property(dev, "i2c-gpio,timeout-ms", 100,
			      &gpio->bit.timeout_ms);
	if (r)
		return r;
	if (gpio->bit.udelay < 2)
		return EINVAL;
	r = pinctrl_apply_default(dev);
	if (r && r != ENOENT)
		return r;
	sda_external = of_count_u8(&dev->of, "i2c-gpio,sda-open-drain") >= 0;
	scl_external = of_count_u8(&dev->of, "i2c-gpio,scl-open-drain") >= 0;
	r = i2c_gpio_request_line(dev, "sda", 0, sda_external,
				  &gpio->sda, &gpio->sda_requested);
	if (r)
		goto fail;
	r = i2c_gpio_request_line(dev, "scl", 1, scl_external,
				  &gpio->scl, &gpio->scl_requested);
	if (r)
		goto fail;
	gpio->bit.data = gpio;
	gpio->bit.setsda = i2c_gpio_setsda;
	gpio->bit.setscl = i2c_gpio_setscl;
	gpio->bit.getsda = i2c_gpio_getsda;
	gpio->bit.getscl = i2c_gpio_getscl;
	strlcpy(gpio->adapter.name, dev->id, sizeof(gpio->adapter.name));
	gpio->adapter.nr = -1;
	gpio->adapter.dev = dev;
	gpio->adapter.of_node = &dev->of;
	gpio->adapter.algo_data = &gpio->bit;
	gpio->adapter.timeout_ms = gpio->bit.timeout_ms;
	r = i2c_bit_add_bus(&gpio->adapter);
	if (!r) {
		dev_info(dev, "i2c-%d: GPIO adapter", gpio->adapter.nr);
		return 0;
	}
fail:
	cleanup = i2c_gpio_release(gpio);
	if (cleanup) {
		dev->remove_pending = true;
		return cleanup;
	}
	return r;
}

static int i2c_gpio_remove(device *dev)
{
	struct i2c_gpio_data *gpio = dev ? dev->data : NULL;

	return gpio ? i2c_gpio_release(gpio) : EINVAL;
}

static const of_match i2c_gpio_match[] = {
	{ "i2c-gpio", NULL },
	{ NULL, NULL },
};

static driver i2c_gpio_driver = {
	.id = "i2c-gpio",
	.name = "GPIO I2C adapter",
	.type = DRIVER_I2C_BUS,
	.data_size = sizeof(struct i2c_gpio_data),
	.probe = i2c_gpio_probe,
	.remove = i2c_gpio_remove,
	.of = (of_match *)i2c_gpio_match,
};

REGISTER_DRIVER(i2c_gpio_driver);
