// SPDX-License-Identifier: LGPL-3.0-or-later
/* Real generic providers and regmap buses operate only on private RAM. */
#define TAG "gpio-regmap-test"
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <linux/gpio.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>
#include <kernel/task/task.h>
#include <kernel/task/sync.h>
#include <kernel/task/context.h>
#include <kernel/core/regmap.h>
#include <kernel/connections/gpio-regmap.h>
#include <kernel/fs/filesystem.h>
#include <kernel/fs/devtmpfs.h>
#include <kernel/mm/vma.h>
#include <kernel/task/fd.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/connections/gpio/gpio-internal.h"
#include "../../drivers/connections/gpio/gpio-cdev.h"

enum regmap_test_mode {
	REGMAP_CLEAR,
	REGMAP_DIRECTION_IN,
	REGMAP_INPUT,
	REGMAP_OUTPUT,
	REGMAP_FIXED,
	REGMAP_CUSTOM,
	REGMAP_SHADOW,
	REGMAP_TEST_MODES,
};

struct regmap_test {
	uint64_t storage[128];
	void *tree;
	device *dev;
	device consumer;
	regmap *map;
	gpio_regmap *gpio;
	struct gpio_regmap_config config;
	uint32_t registers[24], last_register, last_value, fault_register;
	unsigned long valid[1], fixed[1], outputs[1];
	enum regmap_test_mode mode;
	unsigned int reads, writes, checks, failures, removes;
	int read_error, write_error, xlate_error;
	bool bad_mask;
};

static struct regmap_test regmap_tests[REGMAP_TEST_MODES];

static void regmap_test_check(struct regmap_test *test, bool condition, const char *message)
{
	test->checks++;
	if (!condition) {
		test->failures++;
		log_error("GPIO regmap self-test: %s", message);
	}
}

static int regmap_test_read(void *context, uint32_t reg, uint32_t *value)
{
	struct regmap_test *test = context;

	test->reads++;
	if (test->read_error && reg == test->fault_register)
		return test->read_error;
	if (reg % 4 || reg / 4 >= ARRAY_SIZE(test->registers))
		return EINVAL;
	*value = test->registers[reg / 4];
	return 0;
}

static int regmap_test_write(void *context, uint32_t reg, uint32_t value)
{
	struct regmap_test *test = context;

	test->writes++;
	test->last_register = reg;
	test->last_value = value;
	if (test->write_error && reg == test->fault_register)
		return test->write_error;
	if (reg % 4 || reg / 4 >= ARRAY_SIZE(test->registers))
		return EINVAL;
	if (test->mode == REGMAP_CLEAR && reg >= 0x10 && reg < 0x18) {
		test->registers[reg / 4] |= value;
		test->registers[(reg - 0x10) / 4] |= value;
	} else if (test->mode == REGMAP_CLEAR && reg >= 0x20 && reg < 0x28) {
		test->registers[(reg - 0x10) / 4] &= ~value;
		test->registers[(reg - 0x20) / 4] &= ~value;
	} else {
		test->registers[reg / 4] = value;
	}
	return 0;
}

static const regmap_bus regmap_test_bus = {
	.read = regmap_test_read,
	.write = regmap_test_write,
};

static int regmap_test_xlate(gpio_regmap *gpio, uint32_t base, unsigned int offset,
			     uint32_t *reg, uint32_t *mask)
{
	struct regmap_test *test = gpio_regmap_get_drvdata(gpio);

	if (test->xlate_error)
		return test->xlate_error;
	*reg = base + (offset / 8) * 4;
	*mask = test->bad_mask ? 0 : 1U << (7 - offset % 8);
	return 0;
}

static int regmap_test_probe(device *dev)
{
	struct regmap_test *test = dev->data;
	const regmap_config map_config = {
		.reg_bits = 32, .val_bits = 32, .reg_stride = 4, .max_register = 0x5c,
	};
	gpio_desc *desc;
	int r, cleanup;

	regmap_test_check(test, dev->status == DEVICE_PROBING,
			  "provider uses the actual generic probe callback");
	test->map = regmap_init(dev, &regmap_test_bus, test, &map_config);
	if (!test->map)
		return errno ? errno : ENOMEM;
	test->config = (struct gpio_regmap_config) {
		.dev = dev, .map = test->map, .ngpio = 16, .ngpio_per_reg = 8,
		.reg_stride = 4, .reg_dat_base = GPIO_REGMAP_ADDR(0),
		.reg_set_base = 0x10, .reg_dir_out_base = 0x30, .drvdata = test,
		.of_fdt = test->tree, .of_node = of_path_offset(test->tree, "/provider"),
		.of_node_valid = true,
	};
	if (test->mode == REGMAP_CLEAR)
		test->config.reg_clr_base = 0x20;
	if (test->mode == REGMAP_DIRECTION_IN) {
		test->config.reg_dir_out_base = 0;
		test->config.reg_dir_in_base = 0x30;
	}
	if (test->mode == REGMAP_INPUT) {
		test->config.reg_set_base = 0;
		test->config.reg_dir_out_base = 0;
	}
	if (test->mode == REGMAP_OUTPUT) {
		test->config.reg_dat_base = 0;
		test->config.reg_set_base = GPIO_REGMAP_ADDR(0);
		test->config.reg_dir_out_base = 0;
	}
	if (test->mode == REGMAP_FIXED) {
		test->valid[0] = 0xffffUL & ~(1UL << 3);
		test->fixed[0] = (1UL << 1) | (1UL << 2);
		test->outputs[0] = 1UL << 2;
		test->config.valid_mask = test->valid;
		test->config.fixed_direction_mask = test->fixed;
		test->config.fixed_direction_output = test->outputs;
	}
	if (test->mode == REGMAP_CUSTOM)
		test->config.reg_mask_xlate = regmap_test_xlate;
	if (test->mode == REGMAP_SHADOW)
		test->config.reg_set_base = GPIO_REGMAP_ADDR(0);
	r = gpio_regmap_prepare(&test->config, &test->gpio);
	if (r)
		goto exit_map;
	/* The helper must own the bitmap contents after prepare. */
	test->valid[0] = test->fixed[0] = test->outputs[0] = 0;
	r = gpio_regmap_publish(test->gpio);
	if (r) {
		cleanup = gpio_regmap_unregister(test->gpio);
		if (cleanup) {
			dev->remove_pending = true;
			return cleanup;
		}
		test->gpio = NULL;
		goto exit_map;
	}
	desc = gpio_to_desc(gpio_regmap_get_chip(test->gpio), 0, 0);
	regmap_test_check(test, !desc && errno == EPROBE_DEFER,
			  "published provider is hidden until generic STARTED");
	gpiod_put(desc);
	return 0;
exit_map:
	cleanup = regmap_exit(test->map);
	if (cleanup) {
		dev->remove_pending = true;
		return cleanup;
	}
	test->map = NULL;
	return r;
}

static int regmap_test_remove(device *dev)
{
	struct regmap_test *test = dev->data;
	int r;

	test->removes++;
	if (test->gpio) {
		r = gpio_regmap_unregister(test->gpio);
		if (r)
			return r;
		test->gpio = NULL;
	}
	if (test->map) {
		r = regmap_exit(test->map);
		if (r)
			return r;
		test->map = NULL;
	}
	return 0;
}

static const driver regmap_test_driver = {
	.id = "gpio-regmap-test",
	.type = DRIVER_GENERIC,
	.probe = regmap_test_probe,
	.remove = regmap_test_remove,
};

static int regmap_test_tree(struct regmap_test *test)
{
	fdt32_t gpios[] = {cpu_to_fdt32(1), cpu_to_fdt32(9), 0};
	int node;

	test->tree = test->storage;
	if (fdt_create_empty_tree(test->tree, sizeof(test->storage)))
		return EIO;
	node = fdt_add_subnode(test->tree, 0, "consumer");
	if (node < 0 || fdt_setprop(test->tree, node, "reset-gpios", gpios, sizeof(gpios)))
		return EIO;
	node = fdt_add_subnode(test->tree, 0, "provider");
	if (node < 0 || fdt_setprop_u32(test->tree, node, "phandle", 1) ||
	    fdt_setprop_u32(test->tree, node, "#gpio-cells", 2))
		return EIO;
	test->consumer.of = (of_node) {
		.fdt = &test->tree, .node = of_path_offset(test->tree, "/consumer"),
	};
	return 0;
}

static void regmap_test_operations(struct regmap_test *test, gpio_desc *desc)
{
	unsigned int operations;
	uint32_t mask = test->mode == REGMAP_CUSTOM ? 1U << 6 : 1U << 1;
	int r;

	test->registers[1] = mask;
	regmap_test_check(test, gpiod_get_value(desc) == 1,
			  "second bank and register address zero translate correctly");
	if (test->mode == REGMAP_INPUT) {
		operations = test->reads + test->writes;
		regmap_test_check(test, !gpiod_direction_input(desc) &&
				  gpiod_get_direction(desc) == GPIO_DIRECTION_INPUT &&
				  gpiod_direction_output(desc, true) == EINVAL &&
				  gpiod_set_value(desc, true) == EINVAL &&
				  operations == test->reads + test->writes,
				  "input-only direction and rejected writes need no register access");
		return;
	}
	regmap_test_check(test, !gpiod_direction_output(desc, true) &&
			  gpiod_get_direction(desc) == GPIO_DIRECTION_OUTPUT,
			  "direction_output sets data then selects native output direction");
	if (test->mode == REGMAP_CLEAR)
		regmap_test_check(test, test->registers[5] == mask && test->registers[13] == mask,
				  "write-one set uses the second bank and output-enable polarity");
	if (test->mode == REGMAP_DIRECTION_IN)
		regmap_test_check(test, !(test->registers[13] & mask),
				  "input-enable polarity clears the bit for output");
	regmap_test_check(test, !gpiod_set_value(desc, false),
			  "set false follows the native backend");
	if (test->mode == REGMAP_CLEAR)
		regmap_test_check(test, test->last_register == 0x24 && test->last_value == mask,
				  "set false writes the clear register rather than a read-modify-write");
	if (test->mode == REGMAP_OUTPUT) {
		operations = test->reads + test->writes;
		regmap_test_check(test, gpiod_direction_input(desc) == EINVAL &&
				  gpiod_get_direction(desc) == GPIO_DIRECTION_OUTPUT &&
				  operations == test->reads + test->writes,
				  "output-only direction is fixed without direction register access");
	} else {
		regmap_test_check(test, !gpiod_direction_input(desc) &&
				  gpiod_get_direction(desc) == GPIO_DIRECTION_INPUT,
				  "direction_input selects the correct register polarity");
	}
	if (test->mode == REGMAP_CLEAR || test->mode == REGMAP_DIRECTION_IN) {
		uint32_t direction = test->registers[13];

		test->fault_register = 0x14;
		test->write_error = -EACCES;
		r = gpiod_direction_output(desc, true);
		regmap_test_check(test, r == EACCES && test->registers[13] == direction &&
				  test->last_register == 0x14,
				  "failed data write prevents a direction change and normalizes errno");
		test->write_error = 0;
	}
	test->fault_register = 4;
	test->read_error = -EIO;
	regmap_test_check(test, gpiod_get_value(desc) == EIO,
			  "read errors use native positive errno");
	test->read_error = 0;
	if (test->mode == REGMAP_CUSTOM) {
		operations = test->reads + test->writes;
		test->xlate_error = -ERANGE;
		regmap_test_check(test, gpiod_direction_output(desc, true) == ERANGE,
				  "custom translation errors propagate before regmap access");
		test->xlate_error = 0;
		test->bad_mask = true;
		regmap_test_check(test, gpiod_set_value(desc, true) == EINVAL &&
				  operations == test->reads + test->writes,
				  "zero custom masks are rejected without backend access");
		test->bad_mask = false;
	}
}

static void regmap_test_fixed(struct regmap_test *test)
{
	gpio_chip *chip = gpio_regmap_get_chip(test->gpio);
	gpio_desc *input = gpio_to_desc(chip, 1, 0);
	gpio_desc *output = gpio_to_desc(chip, 2, 0);
	gpio_desc *invalid = gpio_to_desc(chip, 3, 0);
	unsigned int operations = test->reads + test->writes;

	regmap_test_check(test, input && output && invalid,
			  "direct descriptors exercise each line policy");
	regmap_test_check(test, gpiod_get_direction(input) == GPIO_DIRECTION_INPUT &&
			  gpiod_direction_output(input, true) == EINVAL &&
			  gpiod_set_value(input, true) == EINVAL,
			  "copied fixed-input bitmap prevents even unrequested output writes");
	regmap_test_check(test, gpiod_direction_input(output) == EINVAL &&
			  gpiod_request(invalid, "reserved") == EINVAL &&
			  gpiod_get_value(invalid) == EINVAL &&
			  gpiod_set_value(invalid, true) == EINVAL &&
			  gpiod_get_direction(invalid) == EINVAL &&
			  gpiod_direction_input(invalid) == EINVAL &&
			  gpiod_direction_output(invalid, false) == EINVAL &&
			  operations == test->reads + test->writes,
			  "every reserved-line operation validates the copied valid mask without I/O");
	regmap_test_check(test, !gpiod_direction_output(output, true) &&
			  (test->registers[4] & (1U << 2)) && !test->registers[12],
			  "fixed output changes only its value register");
	gpiod_put(invalid);
	gpiod_put(output);
	gpiod_put(input);
}

static void regmap_test_lifetime(struct regmap_test *test)
{
	gpio_chip *chip = gpio_regmap_get_chip(test->gpio);
	struct gpio_core_data *core = gpio_chip_core(chip);
	struct gpio_cdev *cdev = core ? core->cdev : NULL;
	struct gpiohandle_request request = {
		.lines = 1, .flags = GPIOHANDLE_REQUEST_OUTPUT, .fd = -1,
	};
	gpio_regmap *saved = test->gpio;
	regmap *map = test->map;
	gpio_desc *desc = gpio_to_desc(chip, 9, 0), *closed;
	file node = {.type = FILE_CHAR, .flags = FILE_READ};
	int opened = ENODEV, r;

	if (cdev) {
		node.rdev = makedev(254, cdev->index);
		opened = devfs_bind(&node);
	}
	r = gpio_line_create_v1(chip, &request);
	regmap_test_check(test, desc && !opened && !r && request.fd >= 0,
			  "real descriptor, chip cdev and task-local line fd pin the provider");
	if (!desc || opened || r || request.fd < 0) {
		gpiod_put(desc);
		if (!opened)
			node.ops->close(&node);
		if (!r && request.fd >= 0)
			fd_close(request.fd);
		return;
	}
	regmap_test_check(test, device_unregister(test->dev) == EBUSY &&
			  test->dev->unregistering && test->gpio == saved && test->map == map &&
			  map->registered && !device_find_by_id(test->dev->id),
			  "failed unregister retains both helper and borrowed map after unpublish");
	closed = gpio_to_desc(chip, 8, 0);
	regmap_test_check(test, !closed && errno == EPROBE_DEFER &&
			  !gpiod_set_value(desc, false),
			  "draining blocks new users but existing users operate");
	gpiod_put(closed);
	gpiod_put(desc);
	if (!opened)
		node.ops->close(&node);
	regmap_test_check(test, device_unregister(test->dev) == EBUSY &&
			  test->gpio == saved && test->map == map,
			  "line fd alone preserves the helper and map for retry");
	if (!r)
		regmap_test_check(test, !fd_close(request.fd), "close the actual line fd");
	regmap_test_check(test, !device_unregister(test->dev) && !test->dev->parent &&
			  !test->gpio && !test->map,
			  "saved-pointer retry unregisters the provider before its map is exited");
}

static int regmap_test_run(struct regmap_test *test)
{
	gpio_desc *desc;
	unsigned int writes;
	int r;

	if (test->gpio || test->map || (test->dev && test->dev->parent))
		return EBUSY;
	test->dev = device_create_by_driver(&regmap_test_driver);
	if (!test->dev)
		return ENOMEM;
	snprintf(test->dev->id, sizeof(test->dev->id), "gpio-regmap-test-%u", test->mode);
	test->dev->data = test;
	if (regmap_test_tree(test))
		return EIO;
	r = device_register(drv_system, test->dev);
	if (!r)
		r = driver_call_probe(test->dev);
	regmap_test_check(test, !r && test->dev->status == DEVICE_STARTED &&
			  test->gpio && test->map,
			  "generic success starts the real RAM regmap GPIO provider");
	if (r)
		goto out;
	desc = gpiod_get(&test->consumer, "reset", 0);
	regmap_test_check(test, desc && gpiod_get_chip(desc) == gpio_regmap_get_chip(test->gpio),
			  "explicit alias resolves a real started provider without copying device OF");
	if (desc)
		regmap_test_operations(test, desc);
	gpiod_put(desc);
	if (test->mode == REGMAP_FIXED)
		regmap_test_fixed(test);
	if (test->mode == REGMAP_SHADOW) {
		desc = gpio_to_desc(gpio_regmap_get_chip(test->gpio), 0, 0);
		test->registers[0] = 1;
		writes = test->writes;
		regmap_test_check(test, desc && !gpiod_set_value(desc, true) &&
				  test->writes == writes + 1,
				  "shared input/output register forces a write even when input already matches");
		gpiod_put(desc);
	}
	if (test->mode == REGMAP_CLEAR)
		regmap_test_lifetime(test);
out:
	if (test->dev->parent || test->dev->unregistering) {
		int cleanup = device_unregister(test->dev);

		if (!r)
			r = cleanup;
	}
	regmap_test_check(test, !test->gpio && !test->map,
			  "checked generic cleanup releases helper before the caller-owned map");
	log_debug("GPIO regmap RAM mode %u: %u checks, %u failures", test->mode,
		 test->checks, test->failures);
	return r ? r : test->failures ? EIO : 0;
}

static int gpio_regmap_worker(void *argument)
{
	task *current = task_current();
	unsigned int failures = 0;

	(void)argument;
	if (!current || current->files)
		return EINVAL;
	current->files = fdtable_new();
	if (!current->files)
		return ENOMEM;
	for (unsigned int mode = 0; mode < REGMAP_TEST_MODES; mode++) {
		struct regmap_test *test = &regmap_tests[mode];

		test->mode = mode;
		if (regmap_test_run(test))
			failures++;
	}
	return failures ? EIO : 0;
}

static int gpio_regmap_selftest(void)
{
	task *worker;
	int r, code = -1;

	worker = task_create_kernel_ex("gpio-regmap-test", gpio_regmap_worker,
				       NULL, TASK_PRIORITY_DEFAULT, false);
	if (!worker)
		return ENOMEM;
	r = task_start(worker);
	if (r) {
		task_free(worker);
		return r;
	}
	r = task_join(worker, &code);
	return r ? r : code;
}

REGISTER_DRIVER_SELFTEST(gpio_regmap, "gpio-regmap", "Generic regmap GPIO RAM self test",
			 gpio_regmap_selftest, SELFTEST_DEFAULT);
