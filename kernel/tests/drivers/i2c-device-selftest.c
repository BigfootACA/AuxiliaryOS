// SPDX-License-Identifier: LGPL-3.0-or-later
/* RAM-only generic device and I2C client ownership regression. */

#define TAG "i2c-device-test"
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <kernel/core/driver.h>
#include <kernel/connections/i2c.h>
#include <kernel/task/sync.h>
#include "i2c-selftest.h"

struct client_fixture {
	uint64_t storage[256];
	fdt tree;
	i2c_adapter adapter;
	i2c_client *client;
	device *bus;
	device *child;
	device *progress;
	unsigned int probes;
	unsigned int removes;
	unsigned int bus_removes;
	unsigned int remove_failures;
	bool ready;
};

struct client_test_data {
	struct client_fixture *fixture;
	i2c_device connection;
};

static struct client_fixture *retained;
static bool running;
static unsigned int passed, failed;

static bool check(bool success, const char *description)
{
	if (success) {
		passed++;
	} else {
		failed++;
		log_error("FAIL: %s", description);
	}
	return success;
}

static int dummy_transfer(i2c_adapter *adapter, i2c_msg *messages,
			  int count, int *done)
{
	(void)adapter;
	(void)messages;
	(void)count;
	*done = 0;
	return ENOTSUP;
}

static const i2c_algorithm dummy_algorithm = {
	.master_xfer = dummy_transfer,
};

static int bus_probe(device *dev)
{
	struct client_test_data *data = dev->data;
	struct client_fixture *fixture = data->fixture;
	int r, cleanup;

	strlcpy(fixture->adapter.name, "i2c-client-test",
		sizeof(fixture->adapter.name));
	fixture->adapter.nr = -1;
	fixture->adapter.dev = dev;
	fixture->adapter.of_node = &dev->of;
	fixture->adapter.algo = &dummy_algorithm;
	r = i2c_add_adapter(&fixture->adapter);
	if (!r) {
		fixture->client = i2c_find_client(&fixture->adapter, 0x43);
		if (fixture->client)
			return 0;
		r = ENODEV;
	}
	if (fixture->adapter.registered) {
		cleanup = i2c_del_adapter(&fixture->adapter);
		if (cleanup) {
			dev->remove_pending = true;
			return cleanup;
		}
	}
	return r;
}

static int bus_remove(device *dev)
{
	struct client_test_data *data = dev->data;
	struct client_fixture *fixture = data->fixture;
	int r;

	fixture->bus_removes++;
	r = fixture->adapter.registered ?
		i2c_del_adapter(&fixture->adapter) : 0;
	if (!r)
		fixture->client = NULL;
	return r;
}

static int child_probe(device *dev)
{
	struct client_test_data *data = dev->data;
	struct client_fixture *fixture = data->fixture;
	int r;

	fixture->probes++;
	r = i2c_device_init(dev, &data->connection);
	if (r)
		return r;
	if (fixture->ready)
		return 0;
	r = i2c_device_release(&data->connection);
	return r ? r : EPROBE_DEFER;
}

static int child_remove(device *dev)
{
	struct client_test_data *data = dev->data;
	struct client_fixture *fixture = data->fixture;

	fixture->removes++;
	if (fixture->remove_failures) {
		fixture->remove_failures--;
		return EBUSY;
	}
	return i2c_device_release(&data->connection);
}

static int progress_probe(device *dev)
{
	struct client_test_data *data = dev->data;

	data->fixture->ready = true;
	return 0;
}

static const driver bus_driver = {
	.id = "i2c-client-test-bus",
	.name = "I2C client RAM bus",
	.type = DRIVER_I2C_BUS,
	.data_size = sizeof(struct client_test_data),
	.probe = bus_probe,
	.remove = bus_remove,
};

static const driver child_driver = {
	.id = "i2c-client-test-child",
	.name = "I2C client ownership fixture",
	.type = DRIVER_GENERIC,
	.data_size = sizeof(struct client_test_data),
	.probe = child_probe,
	.remove = child_remove,
};

static const driver progress_driver = {
	.id = "i2c-client-test-progress",
	.name = "Ordinary device progress fixture",
	.type = DRIVER_GENERIC,
	.data_size = sizeof(struct client_test_data),
	.probe = progress_probe,
};

static int create_tree(struct client_fixture *fixture)
{
	int bus, child, r;

	fixture->tree = fixture->storage;
	r = fdt_create_empty_tree(fixture->tree, sizeof(fixture->storage));
	if (r)
		return EINVAL;
	bus = fdt_add_subnode(fixture->tree, 0, "i2c");
	if (bus < 0)
		return EINVAL;
	r = fdt_setprop_u32(fixture->tree, bus, "#address-cells", 1);
	if (!r)
		r = fdt_setprop_u32(fixture->tree, bus, "#size-cells", 0);
	if (r)
		return EINVAL;
	child = fdt_add_subnode(fixture->tree, bus, "client@43");
	if (child < 0 || fdt_setprop_u32(fixture->tree, child, "reg", 0x43) ||
	    fdt_setprop_string(fixture->tree, child, "compatible",
			       "i2c-client-selftest") ||
	    fdt_add_subnode(fixture->tree, 0, "progress") < 0)
		return EINVAL;
	return 0;
}

static int create_device(struct client_fixture *fixture, const driver *drv,
			 const char *path, device *parent, device **out)
{
	struct client_test_data *data;
	of_node node = { .fdt = &fixture->tree };
	device *dev;
	int parent_node, r;

	node.node = of_path_offset(fixture->tree, path);
	if (node.node < 0)
		return EINVAL;
	dev = device_create_by_driver(drv);
	if (!dev)
		return ENOMEM;
	*out = dev;
	data = dev->data;
	data->fixture = fixture;
	strlcpy(dev->id, drv->id, sizeof(dev->id));
	parent_node = of_parent_offset(fixture->tree, node.node);
	r = device_fill_of_node_with_parent(dev, &node, parent_node);
	if (r)
		return r;
	return device_register(parent, dev);
}

static int dispose_device(device **slot)
{
	device *dev = *slot;
	int r;

	if (!dev)
		return 0;
	if (dev->parent || dev->unregistering) {
		r = device_unregister(dev);
		if (r)
			return r;
	}
	if (dev->children || dev->remove_running || dev->status != DEVICE_STOPPED)
		return EBUSY;
	device_mem_free_all(dev);
	free(dev->data);
	free(dev);
	*slot = NULL;
	return 0;
}

static int dispose_fixture(struct client_fixture *fixture)
{
	int r;

	fixture->remove_failures = 0;
	r = dispose_device(&fixture->child);
	if (!r)
		r = dispose_device(&fixture->bus);
	if (!r)
		r = dispose_device(&fixture->progress);
	if (r)
		return r;
	if (fixture->adapter.registered)
		return EBUSY;
	free(fixture);
	return 0;
}

int i2c_device_selftest(void)
{
	struct client_fixture *fixture;
	struct client_test_data *child;
	int r, cleanup;

	if (__atomic_exchange_n(&running, true, __ATOMIC_ACQ_REL))
		return EBUSY;
	passed = 0;
	failed = 0;
	if (retained) {
		r = dispose_fixture(retained);
		if (r) {
			check(false, "retry retained fixture teardown");
			goto done;
		}
		retained = NULL;
	}
	fixture = zalloc(sizeof(*fixture));
	if (!fixture) {
		r = ENOMEM;
		goto done;
	}
	r = create_tree(fixture);
	if (!check(!r, "create a private RAM device tree"))
		goto cleanup;
	r = create_device(fixture, &bus_driver, "/i2c", drv_system, &fixture->bus);
	if (!check(!r && !driver_call_probe(fixture->bus),
		   "register and probe the dummy I2C controller"))
		goto cleanup;
	r = create_device(fixture, &child_driver, "/i2c/client@43",
			  fixture->bus, &fixture->child);
	if (!check(!r, "register the real generic OF child"))
		goto cleanup;
	child = fixture->child->data;
	r = driver_call_probe(fixture->child);
	if (!check(r == EPROBE_DEFER && fixture->child->status == DEVICE_DEFERRED &&
		   !child->connection.client && !fixture->client->owned_users &&
		   !fixture->client->dev,
		   "a clean deferred probe releases its transport reference"))
		goto cleanup;
	r = create_device(fixture, &progress_driver, "/progress", drv_system,
			  &fixture->progress);
	if (!check(!r && !driver_call_probe(fixture->progress) && fixture->ready,
		   "another ordinary device makes progress"))
		goto cleanup;
	r = driver_call_probe(fixture->child);
	if (!check(!r && fixture->child->status == DEVICE_STARTED &&
		   fixture->probes == 2 && child->connection.dev == fixture->child &&
		   child->connection.client == fixture->client &&
		   fixture->client->dev == fixture->child &&
		   fixture->client->owned_users == 1 && !fixture->adapter.users &&
		   fixture->child->parent == fixture->bus && !fixture->child->res &&
		   fixture->client->of_node.node == fixture->child->of.node &&
		   of_node_get_fdt(&fixture->client->of_node) == fixture->tree &&
		   fixture->client->addr == 0x43 && fixture->child->data == child &&
		   of_parent_offset(fixture->tree, fixture->child->of.node) ==
			fixture->bus->of.node,
		   "a directed generic retry owns the exact OF client"))
		goto cleanup;
	if (!check(i2c_unregister_client(fixture->client) == EBUSY,
		   "an owned client refuses unregister") ||
	    !check(i2c_del_adapter(&fixture->adapter) == EBUSY,
		   "an owned client blocks normal adapter removal") ||
	    !check(i2c_shutdown_adapter(&fixture->adapter) == EBUSY,
		   "shutdown also preserves the owned client"))
		goto cleanup;
	if (!check(device_unregister(fixture->bus) == EBUSY &&
		   !fixture->bus_removes,
		   "the generic parent guard runs before its remove callback"))
		goto cleanup;
	fixture->remove_failures = 1;
	r = device_unregister(fixture->child);
	if (!check(r == EBUSY && fixture->child->remove_pending &&
		   !device_find_by_node(fixture->tree, fixture->child->of.node) &&
		   !fixture->bus->children && child->connection.client &&
		   fixture->client->owned_users == 1,
		   "an unpublished failed child retains its typed owner"))
		goto cleanup;
	if (!check(i2c_del_adapter(&fixture->adapter) == EBUSY &&
		   i2c_shutdown_adapter(&fixture->adapter) == EBUSY,
		   "the retained owner blocks removal outside the child list"))
		goto cleanup;
	r = device_unregister(fixture->bus);
	if (!check(r == EBUSY && fixture->adapter.registered &&
		   !fixture->bus->remove_pending && !fixture->bus_removes &&
		   fixture->bus->bus_registered,
		   "the supplier guard preserves the retained transport before removal"))
		goto cleanup;
	r = device_unregister(fixture->child);
	if (!check(!r && fixture->removes == 2 && !child->connection.client &&
		   !fixture->client->owned_users && !fixture->client->dev,
		   "retry releases the last client owner"))
		goto cleanup;
	r = device_unregister(fixture->bus);
	check(!r && !fixture->adapter.registered && !fixture->client &&
	      !fixture->adapter.users && !mutex_is_locked(&fixture->adapter.bus_lock),
	      "parent removal succeeds after the owner is released");
cleanup:
	cleanup = dispose_fixture(fixture);
	if (cleanup) {
		/* A failed callback keeps its RAM tree and private data valid. */
		retained = fixture;
		check(false, "retain backing while fixture teardown is pending");
	}
	r = failed ? EIO : cleanup;
done:
	log_info("I2C device ownership self test done: %u passed, %u failed",
		 passed, failed);
	__atomic_store_n(&running, false, __ATOMIC_RELEASE);
	return r;
}
