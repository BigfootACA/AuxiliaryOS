// SPDX-License-Identifier: LGPL-3.0-or-later
/* A common regmap survives real child GPIO consumers and checked PCI teardown. */
#define TAG "pci-provider-test"
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <sys/stat.h>
#include <kernel/core/driver.h>
#include <kernel/core/device-snapshot.h>
#include <kernel/task/sync.h>
#include <kernel/core/regmap.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/fs/devtmpfs.h>
#include <kernel/mm/vma.h>
#include <kernel/task/fd.h>
#include <kernel/task/context.h>
#include <kernel/task/task.h>
#include <kernel/pci/pci.h>
#include <kernel/pci/function.h>
#include <kernel/connections/gpio-regmap.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/pci/pci-internal.h"
#include "../../drivers/connections/gpio/gpio-internal.h"
#include "../../drivers/connections/gpio/gpio-cdev.h"

enum provider_mode {
	PROVIDER_EARLY,
	PROVIDER_LATE,
	PROVIDER_OWNER_FAIL,
	PROVIDER_OWNER_DEFER,
	PROVIDER_CHILD_FAIL,
	PROVIDER_DIRECT_CHILD,
	PROVIDER_DIRECT_OWNER,
	PROVIDER_CHILD_REMOVE_FAIL,
	PROVIDER_OWNER_REFERENCE,
	PROVIDER_DIRECT_CHILD_REFERENCE,
	PROVIDER_MODES,
};

struct provider_fixture {
	pci_host_bridge host;
	uint64_t storage[256];
	void *tree;
	uint8_t config[PCI_CFG_SPACE_SIZE];
	device *host_dev, *owner_dev, *child_dev, *dma_dev;
	device consumer;
	pci_dev *endpoint;
	pci_function_child *child;
	regmap *map;
	gpio_regmap *gpio;
	uint32_t registers[8];
	int host_node, function_node;
	enum provider_mode mode;
	unsigned int checks, failures, owner_probes, owner_removes;
	unsigned int child_probes, child_removes;
	int child_remove_error;
	bool host_registered;
};

struct provider_child_data {
	struct provider_fixture *test;
	regmap *map;
};

static struct provider_fixture provider_fixtures[PROVIDER_MODES];
static struct provider_fixture *provider_active;
static const pci_function_driver provider_descriptor;
static const pci_function_child_driver provider_child_descriptor;
static const pci_function_child_driver provider_wrong_child_descriptor;

#define provider_check(test, condition, message) do { \
	(test)->checks++; \
	if (!(condition)) { \
		(test)->failures++; \
		log_error("PCI provider self-test: %s", message); \
	} \
} while (0)

static int provider_config_read(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
				unsigned int where, unsigned int size, uint32_t *value)
{
	struct provider_fixture *test = host->sysdata;

	if (where + size > sizeof(test->config))
		return EINVAL;
	*value = UINT32_MAX;
	if (!bus && !devfn) {
		*value = 0;
		memcpy(value, test->config + where, size);
	}
	return 0;
}

static int provider_config_write(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
				 unsigned int where, unsigned int size, uint32_t value)
{
	struct provider_fixture *test = host->sysdata;

	if (where + size > sizeof(test->config))
		return EINVAL;
	if (bus || devfn || (where >= 0x10 && where < 0x28) || where == 0x30)
		return 0;
	memcpy(test->config + where, &value, size);
	return 0;
}

static int provider_host_probe(device *dev)
{
	struct provider_fixture *test = provider_active;
	int r = EEXIST;

	if (!test || dev != test->host_dev)
		return EINVAL;
	test->host.dev = dev;
	for (unsigned int domain = 0xff90; domain < 0xffb0 && r == EEXIST; domain++) {
		test->host.domain.number = domain;
		r = pci_register_host_bridge(&test->host);
	}
	test->host_registered = !r || pci_host_registration_pending(&test->host);
	if (r) {
		dev->remove_pending = test->host_registered;
		return r;
	}
	test->endpoint = test->host.root_bus->devices;
	if (!test->endpoint || test->endpoint->next) {
		dev->remove_pending = true;
		return EINVAL;
	}
	test->dma_dev = pci_dma_device(test->endpoint);
	return 0;
}

static int provider_host_remove(device *dev)
{
	struct provider_fixture *test = provider_active;
	int r = 0;

	if (!test || dev != test->host_dev)
		return EINVAL;
	if (test->host_registered) {
		r = pci_unregister_host_bridge(&test->host);
		if (!r)
			test->host_registered = false;
	}
	return r;
}

static const driver provider_host_driver = {
	.id = "pci-provider-test-host",
	.type = DRIVER_BUS,
	.probe = provider_host_probe,
	.remove = provider_host_remove,
};

static int provider_child_probe(device *dev)
{
	struct provider_child_data *data = dev->data;
	struct provider_fixture *test = provider_active;
	pci_function_child *child = NULL;
	pci_function_child *wrong = NULL;
	pci_function_owner *parent;
	gpio_desc *early;
	struct gpio_regmap_config config = {
		.dev = dev, .ngpio = 4, .ngpio_per_reg = 4,
		.reg_stride = 4, .reg_dat_base = GPIO_REGMAP_ADDR(0),
		.reg_set_base = GPIO_REGMAP_ADDR(0), .reg_dir_out_base = 8,
		.of_fdt = test->tree, .of_node = test->function_node, .of_node_valid = true,
	};
	int r;

	provider_check(test, data && data->test == test && data->map == test->map,
		       "child receives its own exact runtime initialization");
	if (!data || data->test != test || data->map != test->map)
		return EINVAL;
	config.map = data->map;
	test->child_dev = dev;
	test->child_probes++;
	r = pci_function_child_for_callback(dev, &provider_child_descriptor,
					    PCI_FUNCTION_GPIO, &child);
	provider_check(test, !r && child == test->child,
		       "child callback resolves its actual typed record");
	r = pci_function_child_for_callback(dev, &provider_wrong_child_descriptor,
					    PCI_FUNCTION_GPIO, &wrong);
	provider_check(test, r && !wrong, "foreign child descriptor cannot borrow callback data");
	r = pci_function_child_for_callback(dev, &provider_child_descriptor,
					    PCI_FUNCTION_OWNER, &wrong);
	provider_check(test, r && !wrong, "child callback rejects owner role confusion");
	parent = pci_function_child_parent(child);
	provider_check(test, parent && pci_function_pci_device(parent) == test->endpoint &&
		       pci_function_dma_device(parent) == test->dma_dev,
		       "child borrows the original function and DMA context");
	provider_check(test, dev->status == DEVICE_PROBING && dev->parent == test->owner_dev &&
		       dev->parent->status == DEVICE_STARTED && !of_node_get_fdt(&dev->of),
		       "real child probe follows parent success without duplicate OF identity");
	if (test->mode == PROVIDER_CHILD_FAIL)
		return EIO;
	r = gpio_regmap_prepare(&config, &test->gpio);
	if (!r)
		r = gpio_regmap_publish(test->gpio);
	if (r) {
		if (test->gpio)
			dev->remove_pending = true;
		return r;
	}
	early = gpiod_get(&test->consumer, "reset", 0);
	provider_check(test, !early && errno == EPROBE_DEFER,
		       "published GPIO remains closed inside the actual child probe");
	gpiod_put(early);
	return 0;
}

static int provider_child_remove(device *dev)
{
	struct provider_child_data *data = dev->data;
	struct provider_fixture *test = provider_active;
	pci_function_child *child = NULL;
	int r;

	if (!data || data->test != test || data->map != test->map)
		return EINVAL;
	test->child_removes++;
	r = pci_function_child_for_callback(dev, &provider_child_descriptor,
					    PCI_FUNCTION_GPIO, &child);
	provider_check(test, !r && child == test->child && data->map == test->map &&
		       test->map && test->map->registered && !test->owner_removes,
		       "child removal retains the original parent map");
	if (test->gpio) {
		r = gpio_regmap_unpublish(test->gpio);
		if (r)
			return r;
		if (test->child_remove_error)
			return test->child_remove_error;
		r = gpio_regmap_unregister(test->gpio);
		if (r)
			return r;
		test->gpio = NULL;
	}
	return 0;
}

static const driver provider_child_driver = {
	.id = "pci-provider-test-gpio",
	.type = DRIVER_GENERIC,
	.data_size = sizeof(struct provider_child_data),
	.probe = provider_child_probe,
	.remove = provider_child_remove,
};

static const pci_function_child_driver provider_child_descriptor = {
	.child_driver = &provider_child_driver, .role = PCI_FUNCTION_GPIO,
};

static const pci_function_child_driver provider_wrong_child_descriptor = {
	.child_driver = &provider_child_driver, .role = PCI_FUNCTION_GPIO,
};

static int provider_owner_probe(device *dev)
{
	struct provider_fixture *test = provider_active;
	const regmap_config config = {
		.reg_bits = 32, .val_bits = 32, .reg_stride = 4, .max_register = 28,
	};
	pci_function_owner *owner = NULL;
	pci_function_child *duplicate = NULL;
	struct provider_child_data init;
	device *child_dev;
	int r;

	test->owner_dev = dev;
	test->owner_probes++;
	r = pci_function_for_callback(dev, &provider_descriptor, PCI_FUNCTION_OWNER, &owner);
	if (r)
		return r;
	provider_check(test, dev->status == DEVICE_PROBING && dev->parent->status == DEVICE_STARTED,
		       "actual owner probe follows the host");
	test->map = regmap_init_mmio(dev, test->registers, sizeof(test->registers), &config);
	if (!test->map)
		return errno ? errno : ENOMEM;
	init = (struct provider_child_data) {.test = test, .map = test->map};
	provider_check(test, pci_function_child_publish(owner, &provider_child_descriptor,
						       &init, sizeof(init) - 1,
						       &duplicate) == EINVAL && !duplicate,
		       "runtime child initialization matches its driver size");
	r = pci_function_child_publish(owner, &provider_child_descriptor, &init, sizeof(init),
				       &test->child);
	if (r) {
		regmap_exit(test->map);
		test->map = NULL;
		return r;
	}
	provider_check(test, pci_function_child_publish(owner, &provider_child_descriptor,
						       &init, sizeof(init), &duplicate) == EEXIST &&
		       !duplicate, "one role cannot publish a duplicate child");
	child_dev = pci_function_child_device(test->child);
	test->child_dev = child_dev;
	provider_check(test, child_dev && child_dev->parent == dev &&
		       child_dev->status == DEVICE_STOPPED && !of_node_get_fdt(&child_dev->of),
		       "child is a real registered STOPPED device with private data");
	provider_check(test, child_dev && driver_call_probe(child_dev) == EPROBE_DEFER &&
		       !test->child_probes, "probing parent never admits the child backend");
	return test->mode == PROVIDER_OWNER_FAIL ? EIO :
		test->mode == PROVIDER_OWNER_DEFER ? EPROBE_DEFER : 0;
}

static int provider_owner_remove(device *dev)
{
	struct provider_fixture *test = provider_active;
	pci_function_owner *owner = NULL;
	int r;

	if (!test || dev != test->owner_dev)
		return EINVAL;
	test->owner_removes++;
	r = pci_function_for_callback(dev, &provider_descriptor, PCI_FUNCTION_OWNER, &owner);
	provider_check(test, !r && owner && !test->gpio && test->child_dev &&
		       test->child_dev->status == DEVICE_STOPPED && !test->child_dev->parent,
		       "common backend runs only after complete generic child retirement");
	if (!test->map)
		return EINVAL;
	r = regmap_exit(test->map);
	if (!r)
		test->map = NULL;
	return r;
}

static const driver provider_owner_driver = {
	.id = "pci-provider-test-owner", .type = DRIVER_GENERIC,
	.probe = provider_owner_probe, .remove = provider_owner_remove,
};

static const struct pci_device_id provider_ids[] = {
	{.vendor = 0xfffe, .device = 0x7401, .subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID},
	{0},
};

static const pci_function_driver provider_descriptor = {
	.owner_driver = &provider_owner_driver, .id_table = provider_ids,
};

static int provider_prepare(struct provider_fixture *test)
{
	fdt32_t reg[5] = {0}, gpio[] = {cpu_to_fdt32(1), 0, 0};
	uint32_t identity = 0x7401fffe, class = 0xff000001;
	int node;

	test->tree = test->storage;
	if (fdt_create_empty_tree(test->tree, sizeof(test->storage)))
		return EIO;
	node = fdt_add_subnode(test->tree, 0, "consumer");
	if (node < 0 || fdt_setprop(test->tree, node, "reset-gpios", gpio, sizeof(gpio)))
		return EIO;
	node = fdt_add_subnode(test->tree, 0, "host");
	if (node < 0 || fdt_setprop_u32(test->tree, node, "#address-cells", 3) ||
	    fdt_setprop_u32(test->tree, node, "#size-cells", 2))
		return EIO;
	node = fdt_add_subnode(test->tree, node, "function@0");
	if (node < 0 || fdt_setprop(test->tree, node, "reg", reg, sizeof(reg)) ||
	    fdt_setprop_u32(test->tree, node, "phandle", 1) ||
	    fdt_setprop_u32(test->tree, node, "#gpio-cells", 2))
		return EIO;
	test->function_node = of_path_offset(test->tree, "/host/function@0");
	test->host_node = of_path_offset(test->tree, "/host");
	test->consumer.of = (of_node) {
		.fdt = &test->tree, .node = of_path_offset(test->tree, "/consumer"),
	};
	memcpy(test->config, &identity, sizeof(identity));
	memcpy(test->config + 8, &class, sizeof(class));
	test->host.ops = (struct pci_ops) {
		.read = provider_config_read, .write = provider_config_write,
	};
	test->host.sysdata = test;
	test->host.of_fdt = test->tree;
	test->host.of_node = test->host_node;
	test->host_dev = device_create_by_driver(&provider_host_driver);
	if (!test->host_dev)
		return ENOMEM;
	snprintf(test->host_dev->id, sizeof(test->host_dev->id),
		 "pci-provider-test-%u", test->mode);
	test->host_dev->of = (of_node) {.fdt = &test->tree, .node = test->host_node};
	return device_register(drv_system, test->host_dev);
}

static int provider_open_chip(struct provider_fixture *test, file **node)
{
	gpio_chip *chip = gpio_regmap_get_chip(test->gpio);
	struct gpio_core_data *core = gpio_chip_core(chip);
	struct gpio_cdev *cdev = core ? core->cdev : NULL;
	char path[48];

	if (!cdev)
		return ENODEV;
	snprintf(path, sizeof(path), "/dev/gpiochip%d", cdev->index);
	return file_open(NULL, node, path, FILE_READ | FILE_WRITE);
}

static void provider_close_files(void)
{
	/* Only this worker owns its descriptor table. */
	for (int fd = 0; fd < FD_MAX; fd++) {
		file *pending = fd_get(fd);

		if (!pending)
			continue;
		fd_close(fd);
		file_unref(pending);
	}
}

static void provider_consumer_test(struct provider_fixture *test)
{
	struct gpiohandle_request line = {
		.lines = 1, .lineoffsets = {1}, .flags = GPIOHANDLE_REQUEST_OUTPUT, .fd = -1,
	};
	device_snapshot *snapshot;
	pci_function_child *reference = NULL, *closed = NULL;
	gpio_desc *desc, *denied;
	gpio_chip *chip = gpio_regmap_get_chip(test->gpio);
	mm_struct *mm;
	const uintn_t address = 0x10000000;
	intn_t result = -1;
	file *node = NULL;
	file *new_node = NULL;
	int opened, fd_result, r;

	desc = gpiod_get(&test->consumer, "reset", 0);
	provider_check(test, desc && gpiod_get_chip(desc) == chip &&
		       !gpiod_direction_output(desc, true) && test->registers[0] == 1,
		       "real OF consumer drives GPIO through the parent's RAM regmap");
	opened = provider_open_chip(test, &node);
	provider_check(test, !opened, "real chip file pins the child provider");
	mm = mm_new();
	fd_result = EIO;
	if (mm && !opened &&
	    !mm_map_area(mm, address, PAGE_SIZE, VM_READ | VM_WRITE,
			 VM_PRIVATE | VM_ANON, NULL, 0) &&
	    !mm_write_user(mm, address, &line, sizeof(line))) {
		fd_result = file_ioctl(node, GPIO_GET_LINEHANDLE_IOCTL, address, mm, &result);
		if (!fd_result)
			fd_result = mm_copy_from_user(mm, &line, address, sizeof(line));
	}
	provider_check(test, !fd_result && line.fd >= 0 && line.fd < FD_MAX,
		       "actual line FD pins a distinct GPIO");
	if (!desc || opened || fd_result || line.fd < 0 || line.fd >= FD_MAX) {
		gpiod_put(desc);
		file_unref(node);
		provider_close_files();
		mm_unref(mm);
		return;
	}
	snapshot = device_snapshot_take();
	provider_check(test, snapshot, "ready child lookup holds a generic device snapshot");
	if (snapshot) {
		r = pci_function_child_get_ready(test->owner_dev, &provider_descriptor,
						&provider_child_descriptor, PCI_FUNCTION_GPIO,
						&reference);
		provider_check(test, !r && reference == test->child,
			       "counted child reference resolves the actual GPIO role");
		device_snapshot_release(snapshot);
	}
	if (!reference) {
		gpiod_put(desc);
		file_unref(node);
		fd_close(line.fd);
		mm_unref(mm);
		return;
	}
	r = test->mode == PROVIDER_DIRECT_CHILD_REFERENCE ? driver_call_remove(test->child_dev) :
		pci_unregister_host_bridge(&test->host);
	provider_check(test, r == EBUSY && test->map &&
		       test->map->registered && !test->owner_removes && !test->child_removes,
		       "typed child reference closes publication and preserves the common map");
	if (test->mode == PROVIDER_DIRECT_CHILD_REFERENCE)
		provider_check(test, test->child_dev->status == DEVICE_STARTED &&
			       test->child_dev->remove_pending,
			       "direct busy removal retains the native pending flag");
	denied = gpio_to_desc(chip, 2, 0);
	provider_check(test, !denied && errno == EPROBE_DEFER,
		       "failed typed-child teardown also closes direct GPIO acquisitions");
	gpiod_put(denied);
	r = provider_open_chip(test, &new_node);
	provider_check(test, r == EPROBE_DEFER && !new_node,
		       "new VFS chip opens are closed while a typed reference drains");
	file_unref(new_node);
	if (!opened && mm)
		provider_check(test, file_ioctl(node, GPIO_GET_LINEHANDLE_IOCTL,
					       address, mm, &result) == EPROBE_DEFER,
			       "real chip ioctl cannot acquire draining lines");
	if (reference)
		pci_function_child_put(reference);
	provider_check(test, pci_unregister_host_bridge(&test->host) == EBUSY &&
		       test->child_removes && !test->owner_removes && test->map,
		       "real GPIO descriptor independently keeps the parent map alive");
	provider_check(test, desc && !gpiod_set_value(desc, false),
		       "existing GPIO consumer can finish while the parent drains");
	gpiod_put(desc);
	provider_check(test, pci_unregister_host_bridge(&test->host) == EBUSY && test->map,
		       "chip file and line FD continue pinning common resources");
	file_unref(node);
	provider_check(test, pci_unregister_host_bridge(&test->host) == EBUSY && test->map,
		       "line FD alone prevents parent resource release");
	if (!fd_result) {
		r = fd_close(line.fd);
		provider_check(test, !r, "close the actual retained line FD");
		if (r)
			provider_close_files();
	}
	mm_unref(mm);
	r = pci_unregister_host_bridge(&test->host);
	provider_check(test, !r && !test->map &&
		       !test->gpio && test->owner_removes == 1,
		       "last real child reference permits checked parent and PCI retirement");
	if (!r)
		test->host_registered = false;
	snapshot = device_snapshot_take();
	if (snapshot) {
		r = pci_function_child_get_ready(test->owner_dev, &provider_descriptor,
						&provider_child_descriptor, PCI_FUNCTION_GPIO,
						&closed);
		provider_check(test, r && !closed, "retired child rejects ready consumers");
		device_snapshot_release(snapshot);
	}
}

static int provider_run(struct provider_fixture *test)
{
	bool registered = false;
	unsigned int probes;
	int r, cleanup;

	provider_active = test;
	r = provider_prepare(test);
	if (r)
		return r;
	if (test->mode == PROVIDER_EARLY) {
		r = pci_function_driver_register(&provider_descriptor);
		registered = !r;
		if (r)
			goto done;
	}
	r = driver_call_probe(test->host_dev);
	if (r)
		goto done;
	if (!registered) {
		r = pci_function_driver_register(&provider_descriptor);
		registered = !r;
		if (r)
			goto done;
	} else {
		(void)pci_function_probe_pending(&provider_descriptor);
	}
	provider_check(test, test->owner_probes == 1 && test->child_dev &&
		       device_find_by_node(test->tree, test->function_node) == test->owner_dev,
		       "one canonical function owns its separate child device");
	if (!test->owner_dev || !test->child_dev) {
		r = EIO;
		goto done;
	}
	if (test->mode == PROVIDER_OWNER_FAIL || test->mode == PROVIDER_OWNER_DEFER) {
		provider_check(test, test->owner_dev->status == DEVICE_FAILED &&
			       test->owner_dev->remove_pending && test->map && !test->child_probes,
			       "owner error after child publication retains resources");
	} else if (test->mode == PROVIDER_CHILD_FAIL) {
		provider_check(test, test->owner_dev->status == DEVICE_STARTED && test->map &&
			       test->child_dev->status == DEVICE_FAILED && !test->gpio,
			       "child failure retains its parent and precise failed record");
	} else {
		provider_check(test, test->child_dev->status == DEVICE_STARTED && test->gpio,
			       "normal pending probes really start the child and GPIO provider");
		if (test->mode == PROVIDER_DIRECT_CHILD) {
			provider_check(test, !driver_call_remove(test->child_dev) &&
				       !test->gpio && test->map,
				       "direct child removal preserves the parent's common map");
			probes = test->child_probes;
			provider_check(test, driver_call_probe(test->child_dev) &&
				       test->child_probes == probes,
				       "draining child cannot reprobe");
		} else if (test->mode == PROVIDER_DIRECT_OWNER) {
			provider_check(test, driver_call_remove(test->owner_dev) == EBUSY &&
				       test->map && test->gpio && !test->owner_removes,
				       "supplier links retain the parent until its child is removed");
			provider_check(test, !pci_function_child_unregister(test->child),
				       "remove the child before directly removing its parent");
			provider_check(test, !driver_call_remove(test->owner_dev) && !test->map &&
				       !test->gpio && test->owner_removes == 1,
				       "direct parent removal drains children before common");
		} else if (test->mode == PROVIDER_CHILD_REMOVE_FAIL) {
			test->child_remove_error = EIO;
			provider_check(test, pci_unregister_host_bridge(&test->host) == EIO &&
				       test->map && test->gpio && !test->owner_removes &&
				       device_find_by_id(test->child_dev->id) != test->child_dev,
				       "failed unpublished child cleanup keeps its parent alive");
			test->child_remove_error = 0;
		} else if (test->mode == PROVIDER_OWNER_REFERENCE) {
			device_snapshot *snapshot = device_snapshot_take();
			pci_function_owner *owner = NULL;

			provider_check(test, snapshot, "owner reference takes an actual snapshot");
			if (snapshot) {
				r = pci_function_get_ready(test->owner_dev, &provider_descriptor,
							   PCI_FUNCTION_OWNER, &owner);
				provider_check(test, !r && owner, "get an external owner reference");
				device_snapshot_release(snapshot);
			}
			if (owner) {
				provider_check(test,
					       pci_unregister_host_bridge(&test->host) == EBUSY &&
					       !test->gpio && test->map && !test->owner_removes &&
					       test->child_dev->status == DEVICE_STOPPED &&
					       !test->child_dev->parent,
					       "owner user permits child drain and pins common");
				pci_function_put(owner);
			}
		} else {
			provider_consumer_test(test);
		}
	}
done:
	if (registered) {
		cleanup = pci_function_driver_unregister(&provider_descriptor);
		provider_check(test, !cleanup, "unregister the retained function descriptor");
		if (cleanup)
			return cleanup;
	}
	cleanup = device_unregister(test->host_dev);
	provider_check(test, !cleanup && !test->host_registered && !test->map && !test->gpio,
		       "complete fixture teardown releases every registered provider");
	if (test->child_dev) {
		probes = test->child_probes;
		provider_check(test, driver_call_probe(test->child_dev) &&
			       probes == test->child_probes, "retired child never re-enters probe");
	}
	return cleanup ? cleanup : r ? r : test->failures ? EIO : 0;
}

static int provider_worker(void *argument)
{
	task *current = task_current();
	unsigned int checks = 0, failures = 0;

	(void)argument;
	if (!current || current->files)
		return EINVAL;
	current->files = fdtable_new();
	if (!current->files)
		return ENOMEM;
	for (unsigned int mode = 0; mode < PROVIDER_MODES; mode++) {
		struct provider_fixture *test = &provider_fixtures[mode];
		int r;

		test->mode = mode;
		r = provider_run(test);
		checks += test->checks;
		failures += test->failures;
		if (r) {
			failures++;
			break;
		}
	}
	log_info("PCI function GPIO provider RAM self test done: %u checks, %u failures",
		 checks, failures);
	return failures ? EIO : 0;
}

static int provider_selftest(void)
{
	task *worker;
	int r, code = -1;

	worker = task_create_kernel_ex("pci-provider-test", provider_worker, NULL,
				       TASK_PRIORITY_DEFAULT, false);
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

REGISTER_DRIVER_SELFTEST(pci_provider, "pci-provider", "PCI function GPIO provider RAM self test",
			 provider_selftest, SELFTEST_DEFAULT);
