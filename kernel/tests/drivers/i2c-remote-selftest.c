// SPDX-License-Identifier: LGPL-3.0-or-later
/* Remote addresses use real generic devices and private RAM adapters. */
#define TAG "i2c-remote-test"
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>
#include <kernel/connections/i2c.h>
#include <kernel/tests/selftest.h>
#include "i2c-selftest.h"

struct remote_test {
	uint64_t storage[256], other_storage[64];
	void *tree, *other;
	i2c_adapter adapter;
	device *bus, *consumer, *second;
	i2c_remote_connection *connection, *extra;
	unsigned int checks, failures, calls, legacy_probes, legacy_removes;
	unsigned int final_transactions;
	uint16_t second_address;
	int transfer_error, returned_done, active_release, active_transfer;
	int active_delete, active_shutdown;
	bool retain_probe, active_test, closing;
};

static struct remote_test remote_tests[3];
static struct remote_test *remote_active;
static bool remote_running;

static void remote_check(struct remote_test *test, bool condition, const char *message)
{
	test->checks++;
	if (!condition) {
		test->failures++;
		log_error("I2C remote self-test: %s", message);
	}
}

static int remote_master(i2c_adapter *adapter, i2c_msg *messages, int count, int *done)
{
	struct remote_test *test = adapter->algo_data;
	uint8_t value = 0;
	i2c_msg nested = {.addr = 0x77, .len = 1, .buf = &value};
	int completed = -1;

	(void)messages;
	test->calls++;
	if (test->active_test) {
		test->active_test = false;
		test->active_release = i2c_remote_connection_release(test->connection);
		test->active_transfer = i2c_remote_transfer(test->connection, &nested,
							    1, &completed);
		test->active_delete = i2c_del_adapter(adapter);
		test->active_shutdown = i2c_shutdown_adapter(adapter);
		remote_check(test, !completed, "closed nested transfer reports zero messages");
		test->closing = true;
	}
	*done = test->returned_done < 0 ? count : test->returned_done;
	return test->transfer_error;
}

static const i2c_algorithm remote_algorithm = {.master_xfer = remote_master};

static int remote_bus_probe(device *dev)
{
	struct remote_test *test = dev->data;

	strlcpy(test->adapter.name, dev->id, sizeof(test->adapter.name));
	test->adapter.nr = -1;
	test->adapter.dev = dev;
	test->adapter.of_node = &dev->of;
	test->adapter.algo = &remote_algorithm;
	test->adapter.algo_data = test;
	return i2c_add_adapter(&test->adapter);
}

static int remote_bus_remove(device *dev)
{
	struct remote_test *test = dev->data;

	return test->adapter.registered ? i2c_del_adapter(&test->adapter) : 0;
}

static int remote_consumer_probe(device *dev)
{
	struct remote_test *test = dev->data;
	of_node node = {.fdt = &test->tree, .node = test->bus->of.node};
	i2c_remote_connection *invalid = NULL;
	int r;

	if (dev == test->second)
		return i2c_remote_connection_acquire(dev, &node, test->second_address,
					     &test->extra);
	if (test->bus->status == DEVICE_STARTED) {
		device unpublished = *dev;
		of_node other = {.fdt = &test->other, .node = 0};

		r = i2c_remote_connection_acquire(dev, &node, 0, &invalid);
		remote_check(test, r == EINVAL && !invalid, "broadcast address is rejected");
		r = i2c_remote_connection_acquire(dev, &node, 0x78, &invalid);
		remote_check(test, r == EINVAL && !invalid,
			     "reserved upper addresses are rejected");
		r = i2c_remote_connection_acquire(dev, &other, 0x77, &invalid);
		remote_check(test, r == EINVAL && !invalid, "remote references cannot cross FDTs");
		r = i2c_remote_connection_acquire(&unpublished, &node, 0x77, &invalid);
		remote_check(test, r == ENODEV && !invalid,
			     "an unpublished shadow cannot acquire transport ownership");
		r = i2c_remote_connection_acquire(dev, &node, 0x43, &invalid);
		remote_check(test, r == EBUSY && !invalid,
			     "an existing unbound client is never stolen");
	}
	r = i2c_remote_connection_acquire(dev, &node, 0x77, &test->connection);
	if (!r && test->retain_probe) {
		dev->remove_pending = true;
		return EIO;
	}
	return r;
}

static int remote_consumer_remove(device *dev)
{
	struct remote_test *test = dev->data;
	i2c_remote_connection **slot = dev == test->second ? &test->extra : &test->connection;
	uint8_t value = 0x5a;
	i2c_msg message = {.addr = dev == test->second ? test->second_address : 0x77,
			   .len = 1, .buf = &value};
	int r, done = 0;

	if (!*slot)
		return 0;
	if (!test->closing) {
		r = i2c_remote_transfer(*slot, &message, 1, &done);
		if (r || done != 1)
			return r ? r : EIO;
		test->final_transactions++;
	}
	r = i2c_remote_connection_release(*slot);
	if (!r)
		*slot = NULL;
	return r;
}

static const driver remote_bus_driver = {
	.id = "i2c-remote-test-bus", .type = DRIVER_I2C_BUS,
	.probe = remote_bus_probe, .remove = remote_bus_remove,
};

static const driver remote_consumer_driver = {
	.id = "i2c-remote-test-consumer", .type = DRIVER_GENERIC,
	.probe = remote_consumer_probe, .remove = remote_consumer_remove,
};

static int remote_legacy_probe(i2c_client *client, const i2c_device_id *id)
{
	(void)client;
	(void)id;
	remote_active->legacy_probes++;
	return 0;
}

static int remote_legacy_remove(i2c_client *client)
{
	(void)client;
	remote_active->legacy_removes++;
	return 0;
}

static const i2c_device_id remote_legacy_ids[] = {
	{.name = "remote-legacy"}, {.name = ""},
};
static i2c_driver remote_legacy_driver = {
	.name = "remote-legacy", .id_table = remote_legacy_ids,
	.probe = remote_legacy_probe, .remove = remote_legacy_remove,
};

static int remote_create(struct remote_test *test, const driver *drv, const char *path,
			 device **out)
{
	device *dev = device_create_by_driver(drv);

	if (!dev)
		return ENOMEM;
	*out = dev;
	dev->data = test;
	snprintf(dev->id, sizeof(dev->id), "%s-%u", drv->id, test == &remote_tests[0] ? 0 :
		 test == &remote_tests[1] ? 1 : 2);
	dev->of = (of_node) {.fdt = &test->tree, .node = of_path_offset(test->tree, path)};
	return device_register(drv_system, dev);
}

static int remote_setup(struct remote_test *test)
{
	int bus, child;

	test->tree = test->storage;
	test->other = test->other_storage;
	test->returned_done = -1;
	if (fdt_create_empty_tree(test->tree, sizeof(test->storage)) ||
	    fdt_create_empty_tree(test->other, sizeof(test->other_storage)))
		return EINVAL;
	bus = fdt_add_subnode(test->tree, 0, "i2c");
	if (bus < 0 || fdt_setprop_u32(test->tree, bus, "#address-cells", 1) ||
	    fdt_setprop_u32(test->tree, bus, "#size-cells", 0))
		return EINVAL;
	child = fdt_add_subnode(test->tree, bus, "existing@43");
	if (child < 0 || fdt_setprop_u32(test->tree, child, "reg", 0x43) ||
	    fdt_add_subnode(test->tree, 0, "consumer") < 0 ||
	    fdt_add_subnode(test->tree, 0, "second") < 0)
		return EINVAL;
	if (remote_create(test, &remote_bus_driver, "/i2c", &test->bus) ||
	    remote_create(test, &remote_consumer_driver, "/consumer", &test->consumer) ||
	    remote_create(test, &remote_consumer_driver, "/second", &test->second))
		return EIO;
	return 0;
}

static int remote_cleanup(struct remote_test *test)
{
	device *devices[] = {test->second, test->consumer, test->bus};
	int r;

	test->transfer_error = 0;
	test->returned_done = -1;
	if (remote_legacy_driver.registered) {
		r = i2c_unregister_driver(&remote_legacy_driver);
		if (r)
			return r;
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(devices); i++) {
		if (!devices[i] || (!devices[i]->parent && !devices[i]->unregistering))
			continue;
		r = device_unregister(devices[i]);
		if (r)
			return r;
	}
	return test->connection || test->extra || test->adapter.registered ? EBUSY : 0;
}

static void remote_normal(struct remote_test *test)
{
	i2c_client collision = {.addr = 0x77, .adapter = &test->adapter};
	i2c_client *legacy;
	uint8_t value = 0;
	i2c_msg messages[] = {{.addr = 0x77, .len = 1, .buf = &value},
		{.addr = 0x77, .flags = I2C_M_RD, .len = 1, .buf = &value}};
	unsigned int calls;
	int r, done = -1;

	remote_check(test, driver_call_probe(test->consumer) == EPROBE_DEFER &&
		     test->consumer->status == DEVICE_DEFERRED && !test->connection,
		     "remote consumer defers before its actual adapter starts");
	remote_check(test, !driver_call_probe(test->bus) && test->bus->status == DEVICE_STARTED,
		     "actual generic controller publishes and starts the RAM adapter");
	remote_check(test, !driver_call_probe(test->consumer) && test->connection &&
		     test->consumer->status == DEVICE_STARTED && test->adapter.users == 1,
		     "retry claims the exact remote address without creating a client");
	if (!test->connection)
		return;
	remote_check(test, !i2c_find_client(&test->adapter, 0x77) &&
		     i2c_addr_busy(&test->adapter, 0x77),
		     "claim is busy without a synthetic client");
	strlcpy(collision.name, "remote-legacy", sizeof(collision.name));
	remote_check(test, i2c_register_client(&collision) == EBUSY && !collision.registered,
		     "ordinary client registration respects remote ownership");
	remote_check(test, !i2c_new_client_device(&test->adapter, "remote-legacy", 0x77),
		     "legacy allocation cannot occupy a remote claim");
	remote_check(test, !i2c_register_driver(&remote_legacy_driver) && !test->legacy_probes,
		     "legacy driver registration cannot bind a claimed address");
	remote_check(test, i2c_del_adapter(&test->adapter) == EBUSY &&
		     i2c_shutdown_adapter(&test->adapter) == EBUSY && test->adapter.registered,
		     "both delete and shutdown retain the claimed adapter");
	test->second_address = 0x77;
	remote_check(test, driver_call_probe(test->second) == EBUSY && !test->extra,
		     "a second consumer cannot share the claim");
	test->second_address = 0x76;
	remote_check(test, !driver_call_probe(test->second) && test->extra &&
		     test->adapter.users == 2,
		     "a distinct address has independent counted ownership");
	r = i2c_remote_transfer(test->connection, messages, 2, &done);
	remote_check(test, !r && done == 2,
		     "remote transfer retains native message-count semantics");
	test->returned_done = 1;
	remote_check(test, !i2c_remote_transfer(test->connection, messages, 2, &done) && done == 1,
		     "short message completion remains visible for strict transport validation");
	test->returned_done = 0;
	remote_check(test, !i2c_remote_transfer(test->connection, messages, 2, &done) && !done,
		     "zero completed messages are not silently promoted to a full transfer");
	test->returned_done = -1;
	calls = test->calls;
	messages[1].addr = 0x76;
	remote_check(test, i2c_remote_transfer(test->connection, messages, 2, &done) == EINVAL &&
		     !done && calls == test->calls, "each message must use the claimed address");
	messages[1].addr = 0x77;
	messages[1].flags |= I2C_M_TEN;
	remote_check(test, i2c_remote_transfer(test->connection, messages, 2, &done) == EINVAL &&
		     !done && calls == test->calls,
		     "ten-bit messages cannot bypass the seven-bit claim");
	remote_check(test, !device_unregister(test->second) && !device_unregister(test->consumer) &&
		     !test->connection && !test->extra && !test->adapter.users,
		     "generic removal releases both counted claims");
	legacy = i2c_new_client_device(&test->adapter, "remote-legacy", 0x77);
	remote_check(test, legacy && test->legacy_probes == 1,
		     "released address returns to ordinary legacy client registration");
	if (legacy)
		remote_check(test, !i2c_unregister_client(legacy) && test->legacy_removes == 1,
			     "ordinary legacy client teardown remains intact");
}

static void remote_retained(struct remote_test *test)
{
	remote_check(test, !driver_call_probe(test->bus), "start the retained-case controller");
	test->retain_probe = true;
	remote_check(test, driver_call_probe(test->consumer) == EIO && test->connection &&
		     test->consumer->status == DEVICE_FAILED && test->consumer->remove_pending,
		     "failed probe explicitly retains its connection");
	test->transfer_error = EIO;
	remote_check(test, device_unregister(test->consumer) == EIO && test->connection &&
		     test->consumer->unregistering &&
		     !device_find_by_node(test->tree, test->consumer->of.node),
		     "failed final transaction retains an unpublished consumer's exact handle");
	remote_check(test, i2c_del_adapter(&test->adapter) == EBUSY &&
		     i2c_shutdown_adapter(&test->adapter) == EBUSY,
		     "failed unpublished consumer still blocks adapter teardown");
	test->transfer_error = 0;
	remote_check(test, !device_unregister(test->consumer) && !test->connection &&
		     test->final_transactions == 1,
		     "retry finishes I/O after unpublish before releasing");
}

static void remote_active_case(struct remote_test *test)
{
	uint8_t value = 0;
	i2c_msg message = {.addr = 0x77, .len = 1, .buf = &value};
	i2c_adapter *held;
	int done = 0;

	remote_check(test, !driver_call_probe(test->bus) && !driver_call_probe(test->consumer) &&
		     test->connection, "start the active-transfer consumer");
	test->active_test = true;
	remote_check(test, !i2c_remote_transfer(test->connection, &message, 1, &done) &&
		     done == 1 &&
		     test->active_release == EBUSY && test->active_transfer == EBUSY &&
		     test->active_delete == EBUSY && test->active_shutdown == EBUSY &&
		     test->connection && test->adapter.users == 1,
		     "in-flight release closes admission without waiting under a spinlock or dropping claim");
	remote_check(test, !device_unregister(test->consumer) && !test->connection,
		     "quiescent same-pointer release completes after the transfer exits");
	held = i2c_get_adapter(test->adapter.nr);
	remote_check(test, held == &test->adapter && held->users == 1 &&
		     !i2c_shutdown_adapter(held),
		     "ordinary raw adapter references retain legacy shutdown semantics");
	i2c_put_adapter(held);
}

static int i2c_remote_selftest(void)
{
	int r = 0, cleanup;

	if (__atomic_exchange_n(&remote_running, true, __ATOMIC_ACQ_REL))
		return EBUSY;
	/* Preserve the existing direct-client regression entry and all its assertions. */
	r = i2c_device_selftest();
	if (r)
		goto done;
	for (unsigned int i = 0; i < ARRAY_SIZE(remote_tests); i++) {
		struct remote_test *test = &remote_tests[i];

		remote_active = test;
		if (test->connection || test->extra || test->adapter.registered ||
		    (test->consumer && (test->consumer->parent || test->consumer->unregistering)) ||
		    (test->second && (test->second->parent || test->second->unregistering)) ||
		    (test->bus && (test->bus->parent || test->bus->unregistering))) {
			r = remote_cleanup(test);
			if (r)
				break;
		}
		memzero(test, sizeof(*test));
		r = remote_setup(test);
		if (!r) {
			if (!i)
				remote_normal(test);
			else if (i == 1)
				remote_retained(test);
			else
				remote_active_case(test);
		}
		cleanup = remote_cleanup(test);
		log_debug("I2C remote RAM case %u: %u checks, %u failures", i,
			 test->checks, test->failures);
		if (!r)
			r = cleanup ? cleanup : test->failures ? EIO : 0;
		if (r)
			break;
	}
done:
	__atomic_store_n(&remote_running, false, __ATOMIC_RELEASE);
	return r;
}

REGISTER_DRIVER_SELFTEST(i2c_remote, "i2c-remote", "Remote I2C ownership RAM self test",
			 i2c_remote_selftest, SELFTEST_DEFAULT);
