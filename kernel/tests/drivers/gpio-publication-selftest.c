// SPDX-License-Identifier: LGPL-3.0-or-later
/* Publication uses real generic callbacks and private RAM GPIO providers. */
#define TAG "gpio-publication-test"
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
#include <kernel/fs/filesystem.h>
#include <kernel/fs/devtmpfs.h>
#include <kernel/mm/vma.h>
#include <kernel/task/fd.h>
#include <kernel/task/context.h>
#include <kernel/task/task.h>
#include <kernel/connections/gpio.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/connections/gpio/gpio-internal.h"
#include "../../drivers/connections/gpio/gpio-cdev.h"

enum publication_mode {
	PUBLISH_IN_PROBE,
	PUBLISH_LATE,
	PUBLISH_RETAIN_FAIL,
	PUBLISH_RETAIN_DEFER,
	PUBLISH_CLEAN_DEFER,
	PUBLISH_HOG_DEVICE,
	PUBLISH_HOG_ALIAS,
	PUBLISH_MODES,
};

struct publication_test {
	uint64_t storage[256];
	void *tree;
	device *dev;
	device consumer;
	gpio_chip chip;
	enum publication_mode mode;
	unsigned int checks, failures, probes, removes, operations;
	bool value, output;
};

static struct publication_test publication_tests[PUBLISH_MODES];

#define publication_check(test, condition, message) do { \
	(test)->checks++; \
	if (!(condition)) { \
		(test)->failures++; \
		log_error("GPIO publication self-test: %s", message); \
	} \
} while (0)

static int publication_input(gpio_chip *chip, unsigned int offset)
{
	struct publication_test *test = gpiochip_get_data(chip);

	(void)offset;
	test->operations++;
	test->output = false;
	return 0;
}

static int publication_output(gpio_chip *chip, unsigned int offset, bool value)
{
	struct publication_test *test = gpiochip_get_data(chip);

	(void)offset;
	test->operations++;
	test->output = true;
	test->value = value;
	return 0;
}

static int publication_get(gpio_chip *chip, unsigned int offset)
{
	struct publication_test *test = gpiochip_get_data(chip);

	(void)offset;
	test->operations++;
	return test->value;
}

static int publication_set(gpio_chip *chip, unsigned int offset, bool value)
{
	return publication_output(chip, offset, value);
}

static const gpio_ops publication_ops = {
	.direction_input = publication_input,
	.direction_output = publication_output,
	.get = publication_get,
	.set = publication_set,
};

static int publication_open(struct publication_test *test, file *node)
{
	struct gpio_core_data *core = gpio_chip_core(&test->chip);
	struct gpio_cdev *cdev = core ? core->cdev : NULL;

	if (!cdev)
		return ENODEV;
	*node = (file) {.type = FILE_CHAR, .rdev = makedev(254, cdev->index),
			.flags = FILE_READ};
	return devfs_bind(node);
}

static void publication_closed(struct publication_test *test)
{
	struct gpiohandle_request request = {
		.lines = 1, .flags = GPIOHANDLE_REQUEST_OUTPUT, .fd = -1,
	};
	gpio_desc *desc;
	file node;
	unsigned int operations = test->operations;
	int r;

	desc = gpio_to_desc(&test->chip, 0, 0);
	publication_check(test, !desc && errno == EPROBE_DEFER,
			  "direct descriptor acquisition is closed");
	gpiod_put(desc);
	publication_check(test, !gpiochip_find_by_device(test->dev),
			  "device lookup is closed");
	desc = gpiod_get(&test->consumer, "reset", 0);
	publication_check(test, !desc && errno == EPROBE_DEFER,
			  "OF descriptor acquisition is closed");
	gpiod_put(desc);
	r = publication_open(test, &node);
	publication_check(test, r == EPROBE_DEFER && !node.ops && !node.private,
			  "character-device open is closed without retaining a handle");
	if (!r)
		node.ops->close(&node);
	r = gpio_line_create_v1(&test->chip, &request);
	publication_check(test, r == EPROBE_DEFER && request.fd == -1,
			  "line acquisition is closed");
	if (!r)
		fd_close(request.fd);
	publication_check(test, test->operations == operations,
			  "closed acquisitions perform no GPIO operations");
}

static int publication_probe(device *dev)
{
	struct publication_test *test = dev->data;
	gpio_chip duplicate;
	int r;

	test->probes++;
	publication_check(test, dev->status == DEVICE_PROBING,
			  "provider enters the actual generic probe callback");
	if (test->mode == PUBLISH_CLEAN_DEFER && test->probes == 1)
		return EPROBE_DEFER;
	r = gpiochip_prepare(&test->chip);
	if (r)
		return r;
	duplicate = test->chip;
	duplicate.registered = false;
	duplicate.core_data = NULL;
	duplicate.next = NULL;
	publication_check(test, gpiochip_add(&duplicate) == EEXIST,
			  "hidden prepared provider reserves its identity");
	publication_closed(test);
	if (test->mode == PUBLISH_LATE)
		return 0;
	r = gpiochip_publish(&test->chip);
	if (r)
		return r;
	publication_closed(test);
	if (test->mode == PUBLISH_RETAIN_FAIL || test->mode == PUBLISH_RETAIN_DEFER) {
		dev->remove_pending = true;
		return test->mode == PUBLISH_RETAIN_FAIL ? EIO : EPROBE_DEFER;
	}
	return 0;
}

static int publication_remove(device *dev)
{
	struct publication_test *test = dev->data;

	test->removes++;
	return test->chip.registered ? gpiochip_remove(&test->chip) : 0;
}

static const driver publication_driver = {
	.id = "gpio-publication-test",
	.type = DRIVER_GENERIC,
	.probe = publication_probe,
	.remove = publication_remove,
};

static int publication_tree(struct publication_test *test)
{
	fdt32_t gpios[] = {cpu_to_fdt32(1), 0, 0};
	int provider, consumer, hog;

	test->tree = test->storage;
	if (fdt_create_empty_tree(test->tree, sizeof(test->storage)))
		return EIO;
	consumer = fdt_add_subnode(test->tree, 0, "consumer");
	if (consumer < 0 || fdt_setprop(test->tree, consumer, "reset-gpios",
				      gpios, sizeof(gpios)))
		return EIO;
	provider = fdt_add_subnode(test->tree, 0, "provider");
	if (provider < 0 || fdt_setprop_u32(test->tree, provider, "phandle", 1) ||
	    fdt_setprop_u32(test->tree, provider, "#gpio-cells", 2))
		return EIO;
	if (test->mode == PUBLISH_HOG_DEVICE || test->mode == PUBLISH_HOG_ALIAS) {
		hog = fdt_add_subnode(test->tree, provider, "hog");
		if (hog < 0 || fdt_setprop(test->tree, hog, "gpio-hog", NULL, 0))
			return EIO;
	}
	provider = of_path_offset(test->tree, "/provider");
	test->consumer.of = (of_node) {
		.fdt = &test->tree, .node = of_path_offset(test->tree, "/consumer"),
	};
	if (test->mode == PUBLISH_IN_PROBE || test->mode == PUBLISH_HOG_ALIAS) {
		test->chip.of_node_valid = true;
		test->chip.of_fdt = test->tree;
		test->chip.of_node = provider;
	} else {
		test->dev->of = (of_node) {.fdt = &test->tree, .node = provider};
	}
	return 0;
}

static void publication_ready(struct publication_test *test)
{
	struct gpiohandle_request request = {
		.lines = 1, .flags = GPIOHANDLE_REQUEST_OUTPUT, .fd = -1,
	};
	mm_struct mm = {0};
	gpio_desc *desc;
	file node;
	int r;

	if (!test->chip.of_node_valid)
		publication_check(test, gpiochip_find_by_device(test->dev) == &test->chip,
				  "device lookup resolves the ready provider");
	desc = gpiod_get(&test->consumer, "reset", 0);
	publication_check(test, desc && gpiod_get_chip(desc) == &test->chip,
			  "OF lookup resolves the actual started provider");
	publication_check(test, desc && !gpiod_request(desc, "publication-test"),
			  "ready provider accepts a request");
	publication_check(test, desc && !gpiod_direction_output(desc, true) && test->value,
			  "ready descriptor controls private RAM GPIO");
	r = publication_open(test, &node);
	publication_check(test, !r, "real character-device open pins provider");
	if (test->mode == PUBLISH_IN_PROBE) {
		publication_check(test, !gpiochip_unpublish(&test->chip) &&
				  !gpiochip_unpublish(&test->chip),
				  "explicit unpublish is idempotent");
		publication_closed(test);
	}
	publication_check(test, driver_call_remove(test->dev) == EBUSY &&
			  test->chip.registered && test->dev->remove_pending,
			  "busy generic remove preserves provider and resources");
	publication_closed(test);
	publication_check(test, gpiochip_publish(&test->chip) == EBUSY,
			  "draining provider cannot be republished");
	if (!r) {
		publication_check(test, node.ops->ioctl(&node, GPIO_GET_LINEHANDLE_IOCTL,
						      0, &mm, NULL) == EPROBE_DEFER,
				  "existing chip handle cannot acquire lines while draining");
	}
	publication_check(test, desc && !gpiod_set_value(desc, false) && !test->value,
			  "existing descriptor remains usable while draining");
	gpiod_free(desc);
	publication_check(test, desc && gpiod_request(desc, "closed") == EPROBE_DEFER,
			  "an existing descriptor cannot acquire a new request while draining");
	gpiod_put(desc);
	publication_check(test, driver_call_remove(test->dev) == EBUSY,
			  "chip handle alone pins checked removal");
	if (!r)
		node.ops->close(&node);
	publication_check(test, !driver_call_remove(test->dev) &&
			  test->dev->status == DEVICE_STOPPED && !test->chip.registered &&
			  !test->chip.core_data, "retry releases all provider storage");
	publication_check(test, !driver_call_probe(test->dev),
			  "a complete removal permits a fresh prepared provider");
	if (test->mode == PUBLISH_LATE)
		publication_check(test, !gpiochip_publish(&test->chip), "publish after reprobe");
	r = gpio_line_create_v1(&test->chip, &request);
	publication_check(test, !r && request.fd >= 0, "real line handle pins its descriptor");
	publication_check(test, device_unregister(test->dev) == EBUSY &&
			  test->dev->unregistering && test->chip.registered &&
			  device_find_by_id(test->dev->id) != test->dev,
			  "failed unregister retains an unpublished provider for retry");
	publication_closed(test);
	if (!r)
		publication_check(test, !fd_close(request.fd), "close actual line handle");
	publication_check(test, !device_unregister(test->dev) && !test->dev->parent &&
			  !test->chip.registered, "retry completes unpublished generic removal");
}

static int publication_run(struct publication_test *test)
{
	gpio_chip duplicate;
	int r;

	test->dev = device_create_by_driver(&publication_driver);
	if (!test->dev)
		return ENOMEM;
	snprintf(test->dev->id, sizeof(test->dev->id), "gpio-publication-test-%u", test->mode);
	test->dev->data = test;
	test->chip = (gpio_chip) {
		.label = test->dev->id, .dev = test->dev, .ops = &publication_ops,
		.driver_data = test, .ngpio = 1, .base = -1,
	};
	if (publication_tree(test) || device_register(drv_system, test->dev))
		return EIO;
	r = driver_call_probe(test->dev);
	if (test->mode == PUBLISH_HOG_DEVICE || test->mode == PUBLISH_HOG_ALIAS) {
		publication_check(test, r == ENOTSUP && !test->chip.registered &&
				  !test->chip.core_data && !test->operations,
				  "staged hogs are rejected before any publication or operation");
	} else if (test->mode == PUBLISH_RETAIN_FAIL || test->mode == PUBLISH_RETAIN_DEFER) {
		int expected = test->mode == PUBLISH_RETAIN_FAIL ? EIO : EPROBE_DEFER;

		publication_check(test, r == expected &&
				  test->dev->status == DEVICE_FAILED && test->dev->remove_pending,
				  "failed probe retains published storage for checked cleanup");
		publication_closed(test);
		publication_check(test, !driver_call_remove(test->dev) && !test->chip.registered,
				  "failed probe storage is released by generic remove");
	} else {
		if (test->mode == PUBLISH_CLEAN_DEFER) {
			publication_check(test, r == EPROBE_DEFER &&
					  test->dev->status == DEVICE_DEFERRED &&
					  !test->chip.core_data,
					  "clean deferred probe publishes nothing");
			r = driver_call_probe(test->dev);
		}
		publication_check(test, !r && test->dev->status == DEVICE_STARTED,
				  "generic core actually starts provider");
		if (r)
			return r;
		duplicate = test->chip;
		duplicate.registered = false;
		duplicate.core_data = NULL;
		duplicate.next = NULL;
		publication_check(test, gpiochip_add(&duplicate) == EEXIST,
				  "prepared provider reserves its identity and base");
		if (test->mode == PUBLISH_LATE) {
			publication_closed(test);
			publication_check(test, !gpiochip_publish(&test->chip),
					  "started provider accepts an explicit publish request");
		}
		publication_ready(test);
	}
	if (test->dev->parent || test->dev->unregistering)
		publication_check(test, !device_unregister(test->dev), "final fixture unregister");
	publication_check(test, !test->chip.registered && !test->chip.core_data,
			  "fixture retains no provider storage");
	return test->failures ? EIO : 0;
}

static int gpio_publication_worker(void *argument)
{
	unsigned int checks = 0, failures = 0;
	task *current = task_current();

	(void)argument;
	if (!current || current->files)
		return EINVAL;
	current->files = fdtable_new();
	if (!current->files)
		return ENOMEM;

	for (unsigned int mode = 0; mode < PUBLISH_MODES; mode++) {
		struct publication_test *test = &publication_tests[mode];

		test->mode = mode;
		if (publication_run(test))
			failures++;
		checks += test->checks;
		failures += test->failures;
	}
	log_info("GPIO publication RAM self test done: %u checks, %u failures", checks, failures);
	return failures ? EIO : 0;
}

static int gpio_publication_selftest(void)
{
	task *worker;
	int r, code = -1;

	worker = task_create_kernel_ex("gpio-publication-test", gpio_publication_worker,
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

REGISTER_DRIVER_SELFTEST(gpio_publication, "gpio-publication",
			"Staged GPIO publication RAM self test", gpio_publication_selftest,
			SELFTEST_DEFAULT);
