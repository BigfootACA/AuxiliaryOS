// SPDX-License-Identifier: LGPL-3.0-or-later
/* Function ownership uses real generic callbacks and RAM configuration space. */
#define TAG "pci-function-test"
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <list.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <kernel/core/driver.h>
#include <kernel/core/device-snapshot.h>
#include <kernel/core/log.h>
#include <kernel/pci/pci.h>
#include <kernel/pci/function.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/pci/pci-internal.h"

#define FUNCTION_TEST_VENDOR 0xfffeU
#define FUNCTION_TEST_DEVICE 0x7400U

enum function_test_mode {
	FUNCTION_EARLY,
	FUNCTION_LATE,
	FUNCTION_FAIL,
	FUNCTION_DEFER,
	FUNCTION_RETAIN,
	FUNCTION_ANONYMOUS,
	FUNCTION_DISABLED,
	FUNCTION_BAD_NODE,
	FUNCTION_UNREGISTER_DEFERRED,
	FUNCTION_REMOVE_READY,
	FUNCTION_MAC_READY,
	FUNCTION_MAC_DEFER,
	FUNCTION_MAC_RETAIN,
	FUNCTION_MAC_REFERENCE,
	FUNCTION_TEST_MODES,
};

struct function_test_fixture {
	pci_host_bridge host;
	uint64_t storage[256];
	fdt tree;
	device *parent, *owner, *dma;
	pci_dev *endpoint;
	uint8_t config[PCI_CFG_SPACE_SIZE];
	int host_node, function_node;
	enum function_test_mode mode;
	unsigned int probes, removes, writes, checks, failures;
	bool registered, host_probing, parent_deferred, owned;
	int prepare_error, remove_error;
	pci_function_child *children[2];
	unsigned int child_probes[2], child_removes[2];
	bool child_owned[2];
	int child_probe_error, child_remove_error;
};

static struct function_test_fixture function_fixtures[FUNCTION_TEST_MODES];
static struct function_test_fixture *function_active;

#define function_check(test, condition, message) do { \
	(test)->checks++; \
	if (!(condition)) { \
		(test)->failures++; \
		log_error("function self-test: %s", message); \
	} \
} while (0)

static int function_test_read(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
			      unsigned int where, unsigned int size, uint32_t *value)
{
	struct function_test_fixture *test = host->sysdata;

	if (where + size > sizeof(test->config))
		return EINVAL;
	*value = UINT32_MAX;
	if (bus || devfn)
		return 0;
	*value = 0;
	memcpy(value, test->config + where, size);
	return 0;
}

static int function_test_write(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
			       unsigned int where, unsigned int size, uint32_t value)
{
	struct function_test_fixture *test = host->sysdata;

	if (where + size > sizeof(test->config))
		return EINVAL;
	if (bus || devfn)
		return 0;
	test->writes++;
	/* BARs and ROM are absent; probe masks always read zero. */
	if ((where >= 0x10 && where < 0x28) || where == 0x30)
		return 0;
	memcpy(test->config + where, &value, size);
	return 0;
}

static int function_test_host_probe(device *parent)
{
	struct function_test_fixture *test = function_active;
	int r = EEXIST;

	if (!test || parent != test->parent || parent->status != DEVICE_PROBING)
		return EINVAL;
	test->host.dev = parent;
	for (unsigned int domain = 0xffd0U; domain <= 0xffefU && r == EEXIST; domain++) {
		test->host.domain.number = domain;
		r = pci_register_host_bridge(&test->host);
	}
	test->registered = !r || pci_host_registration_pending(&test->host);
	if (r) {
		if (test->registered)
			parent->remove_pending = true;
		return r;
	}
	test->endpoint = test->host.root_bus->devices;
	if (!test->endpoint || test->endpoint->next)
		return EINVAL;
	test->dma = pci_dma_device(test->endpoint);
	if (test->mode == FUNCTION_UNREGISTER_DEFERRED)
		test->owner = device_find_by_node(test->tree, test->function_node);
	if (test->mode == FUNCTION_EARLY) {
		test->owner = device_find_by_node(test->tree, test->function_node);
		test->host_probing = test->owner && test->owner->parent == parent &&
			parent->status == DEVICE_PROBING && !test->probes;
		if (test->owner)
			test->parent_deferred = driver_call_probe(test->owner) == EPROBE_DEFER &&
				!test->probes && test->owner->status != DEVICE_STARTED;
	}
	return 0;
}

static int function_test_host_remove(device *parent)
{
	struct function_test_fixture *test = function_active;
	int r = 0;

	if (!test || parent != test->parent)
		return EINVAL;
	if (test->registered) {
		r = pci_unregister_host_bridge(&test->host);
		if (!r)
			test->registered = false;
	}
	return r;
}

static const driver function_test_host_driver = {
	.id = "pci-function-test-host",
	.name = "PCI function ownership RAM host",
	.type = DRIVER_BUS,
	.probe = function_test_host_probe,
	.remove = function_test_host_remove,
};

static int function_test_tree(struct function_test_fixture *test)
{
	fdt32_t reg[5] = {0};
	int node;

	if (test->tree)
		return 0;
	test->tree = test->storage;
	if (fdt_create_empty_tree(test->tree, sizeof(test->storage)))
		return EIO;
	node = fdt_add_subnode(test->tree, 0, "host");
	if (node < 0 || fdt_setprop_u32(test->tree, node, "#address-cells", 3) ||
	    fdt_setprop_u32(test->tree, node, "#size-cells", 2))
		return EIO;
	if (test->mode != FUNCTION_ANONYMOUS) {
		node = fdt_add_subnode(test->tree, node, "function@0");
		if (node < 0)
			return EIO;
		if (test->mode == FUNCTION_BAD_NODE)
			reg[0] = cpu_to_fdt32(1);
		if (fdt_setprop(test->tree, node, "reg", reg, sizeof(reg)))
			return EIO;
		if (test->mode == FUNCTION_DISABLED &&
		    fdt_setprop_string(test->tree, node, "status", "disabled"))
			return EIO;
	}
	test->host_node = of_path_offset(test->tree, "/host");
	test->function_node = of_path_offset(test->tree, "/host/function@0");
	return test->host_node < 0 ? EIO : 0;
}

static int function_test_start(struct function_test_fixture *test)
{
	uint32_t identity = (FUNCTION_TEST_DEVICE << 16) | FUNCTION_TEST_VENDOR;
	uint32_t class = 0xff000001U;
	int r;

	function_active = test;
	r = function_test_tree(test);
	if (r)
		return r;
	memzero(&test->host, sizeof(test->host));
	memzero(test->config, sizeof(test->config));
	memcpy(test->config, &identity, sizeof(identity));
	memcpy(test->config + 8, &class, sizeof(class));
	test->host.ops = (struct pci_ops) {
		.read = function_test_read, .write = function_test_write,
	};
	test->host.sysdata = test;
	test->host.of_fdt = test->tree;
	test->host.of_node = test->host_node;
	test->parent = device_create_by_driver(&function_test_host_driver);
	if (!test->parent)
		return ENOMEM;
	snprintf(test->parent->id, sizeof(test->parent->id), "pci-function-test-%u", test->mode);
	test->parent->of = (of_node) {.fdt = &test->tree, .node = test->host_node};
	r = device_register(drv_system, test->parent);
	if (!r)
		r = driver_call_probe(test->parent);
	return r;
}

static int function_test_stop(struct function_test_fixture *test)
{
	int r;

	function_active = test;
	test->remove_error = 0;
	if (test->registered) {
		r = pci_unregister_host_bridge(&test->host);
		if (r)
			return r;
		test->registered = false;
	}
	if (test->parent && (test->parent->parent || test->parent->unregistering)) {
		r = device_unregister(test->parent);
		if (r)
			return r;
	}
	if (test->parent) {
		device_mem_free_all(test->parent);
		free(test->parent);
		test->parent = NULL;
	}
	return 0;
}

struct function_test_private {
	uint32_t magic;
	unsigned int probes, removes;
};

static const struct pci_function_driver function_test_driver;

struct function_test_child_data {
	struct function_test_fixture *test;
	enum pci_function_role role;
};

static const pci_function_child_driver function_mac_driver,
	function_gpio_driver;

static int function_child_prepare(device *dev)
{
	struct function_test_child_data *data = dev->data;
	struct function_test_fixture *test = data->test;
	bool mac = data->role == PCI_FUNCTION_MAC;
	const pci_function_child_driver *descriptor =
		mac ? &function_mac_driver : &function_gpio_driver;
	pci_function_child *child = NULL, *wrong = NULL;
	int r;

	test->child_probes[mac]++;
	r = pci_function_child_for_callback(dev, descriptor, data->role,
					    &child);
	function_check(
		test,
		!r && child &&
			pci_function_dma_device(
				pci_function_child_parent(child)) == test->dma,
		"typed child callback borrows the original PCI DMA identity");
	function_check(
		test,
		dev->parent == test->owner &&
			test->owner->status == DEVICE_STARTED && !dev->res &&
			!of_node_get_fdt(&dev->of),
		"MAC and GPIO wait for owner readiness without duplicate firmware identity");
	r = pci_function_child_for_callback(
		dev, mac ? &function_gpio_driver : &function_mac_driver,
		data->role, &wrong);
	function_check(test, r == EINVAL && !wrong,
		       "a foreign child role cannot expose callback state");
	if (mac && test->mode == FUNCTION_MAC_DEFER && test->child_probe_error)
		return test->child_probe_error;
	test->child_owned[mac] = true;
	if (mac && test->mode == FUNCTION_MAC_RETAIN) {
		dev->remove_pending = true;
		return EIO;
	}
	return 0;
}

static int function_child_release(device *dev)
{
	struct function_test_child_data *data = dev->data;
	struct function_test_fixture *test = data->test;
	bool mac = data->role == PCI_FUNCTION_MAC;
	const pci_function_child_driver *descriptor =
		mac ? &function_mac_driver : &function_gpio_driver;
	pci_function_child *child = NULL;
	int r = pci_function_child_for_callback(dev, descriptor, data->role,
						&child);

	function_check(
		test, !r && child && !test->removes,
		"child cleanup runs before the parent backend releases common resources");
	test->child_removes[mac]++;
	if (mac && test->child_remove_error)
		return test->child_remove_error;
	test->child_owned[mac] = false;
	return r;
}

static const driver function_mac_child = {
	.id = "pci-function-test-mac",
	.type = DRIVER_GENERIC,
	.data_size = sizeof(struct function_test_child_data),
	.probe = function_child_prepare,
	.remove = function_child_release,
};

static const driver function_gpio_child = {
	.id = "pci-function-test-gpio",
	.type = DRIVER_GENERIC,
	.data_size = sizeof(struct function_test_child_data),
	.probe = function_child_prepare,
	.remove = function_child_release,
};

static const pci_function_child_driver function_mac_driver = {
	.child_driver = &function_mac_child,
	.role = PCI_FUNCTION_MAC,
};

static const pci_function_child_driver function_gpio_driver = {
	.child_driver = &function_gpio_child,
	.role = PCI_FUNCTION_GPIO,
};

static int function_test_prepare(device *owner)
{
	struct function_test_fixture *test = function_active;
	struct function_test_private *state = owner->data;
	pci_function_owner *connection = NULL, *ready = NULL;
	int r;

	if (!test || !state)
		return EINVAL;
	test->owner = owner;
	test->probes++;
	state->probes++;
	state->magic = 0x66756e63U;
	r = pci_function_for_callback(owner, &function_test_driver,
				      PCI_FUNCTION_OWNER, &connection);
	function_check(test, !r && connection, "probe resolves its typed connection");
	r = pci_function_for_callback(owner, &function_test_driver,
				      (enum pci_function_role)1, &ready);
	function_check(test, r && !ready, "probe rejects an unsupported connection role");
	function_check(test, owner->status == DEVICE_PROBING &&
		       owner->parent == test->parent && test->parent->status == DEVICE_STARTED,
		       "real generic callback waits for its started host");
	r = pci_function_get_ready(owner, &function_test_driver, PCI_FUNCTION_OWNER, &ready);
	function_check(test, r && !ready, "a probing owner is unavailable to ready consumers");
	if (ready)
		pci_function_put(ready);
	function_check(test, connection && pci_function_pci_device(connection) == test->endpoint &&
		       pci_function_dma_device(connection) == test->dma,
		       "function and original DMA identities stay separate");
	function_check(test, !owner->res, "function config reg is not generic MMIO");
	if (test->mode == FUNCTION_RETAIN) {
		test->owned = true;
		owner->remove_pending = true;
	}
	if (test->mode >= FUNCTION_MAC_READY) {
		struct function_test_child_data data = {
			.test = test,
			.role = PCI_FUNCTION_MAC,
		};
		pci_function_child *duplicate = NULL;

		r = pci_function_child_publish(connection, &function_mac_driver,
					       &data, sizeof(data),
					       &test->children[1]);
		if (r)
			return r;
		function_check(
			test,
			pci_function_child_publish(
				connection, &function_mac_driver, &data,
				sizeof(data), &duplicate) == EEXIST &&
				!duplicate,
			"one live MAC per function rejects duplicate role publication");
		data.role = PCI_FUNCTION_GPIO;
		return pci_function_child_publish(connection,
						  &function_gpio_driver, &data,
						  sizeof(data),
						  &test->children[0]);
	}
	return test->prepare_error;
}

static int function_test_release(device *owner)
{
	struct function_test_fixture *test = function_active;
	struct function_test_private *state = owner->data;
	pci_function_owner *connection = NULL;
	int r;

	if (!test || !state)
		return EINVAL;
	test->removes++;
	if (test->mode >= FUNCTION_MAC_READY)
		function_check(
			test, !test->child_owned[0] && !test->child_owned[1],
			"both child roles retire before parent resource cleanup");
	state->removes++;
	r = pci_function_for_callback(owner, &function_test_driver,
				      PCI_FUNCTION_OWNER, &connection);
	function_check(test, !r && connection &&
		       pci_function_dma_device(connection) == test->dma,
		       "remove resolves the saved unpublished connection");
	if (test->mode == FUNCTION_REMOVE_READY) {
		function_check(test, device_find_by_id(owner->id) == owner &&
			       list_lookup_data(test->parent->children, owner),
			       "direct generic remove keeps the owner published");
	} else {
		function_check(test, device_find_by_id(owner->id) != owner &&
			       !list_lookup_data(test->parent->children, owner),
			       "generic unregister unpublishes before callback");
	}
	if (test->remove_error)
		return test->remove_error;
	test->owned = false;
	return 0;
}

static const driver function_test_owner_driver = {
	.id = "pci-function-test-owner",
	.name = "PCI function ownership RAM backend",
	.type = DRIVER_GENERIC,
	.data_size = sizeof(struct function_test_private),
	.probe = function_test_prepare,
	.remove = function_test_release,
};

static const struct pci_device_id function_test_ids[] = {
	{.vendor = FUNCTION_TEST_VENDOR, .device = FUNCTION_TEST_DEVICE,
	 .subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID},
	{0},
};

static const struct pci_function_driver function_test_driver = {
	.owner_driver = &function_test_owner_driver,
	.id_table = function_test_ids,
};

static const struct pci_function_driver function_test_wrong_driver = {
	.owner_driver = &function_test_owner_driver,
	.id_table = function_test_ids,
};

static void function_test_identity(struct function_test_fixture *test)
{
	device *owner = test->owner, *dma = test->dma;

	function_check(test, owner && owner->driver && owner->data &&
		       !strcmp(owner->driver->id, function_test_owner_driver.id),
		       "owner has the actual generic backend and private allocation");
	function_check(test, dma && dma != owner && !dma->driver &&
		       device_find_by_id(dma->id) != dma && dma->parent == test->parent &&
		       dma->dma_requester_valid && !dma->dma_requester_id &&
		       of_node_get_fdt(&dma->of) == test->tree && dma->of.node == test->host_node,
		       "bare DMA endpoint keeps host OF and unmodified RID");
	if (!owner)
		return;
	if (test->mode == FUNCTION_ANONYMOUS) {
		function_check(test, !of_node_get_fdt(&owner->of),
			       "anonymous PCI-ID owner invents no OF alias");
	} else {
		function_check(test, of_node_get_fdt(&owner->of) == test->tree &&
			       owner->of.node == test->function_node && !owner->of.match &&
			       device_find_by_node(test->tree, test->function_node) == owner,
			       "one canonical owner keeps function OF independently of DMA");
	}
}

static void function_test_ready(struct function_test_fixture *test)
{
	pci_function_owner *connection = NULL, *wrong = NULL;
	device_snapshot *snapshot;
	unsigned int writes = test->writes;
	int r;

	function_check(test, test->owner->status == DEVICE_STARTED && test->probes == 1,
		       "actual generic success starts the owner once");
	snapshot = device_snapshot_take();
	function_check(test, snapshot, "take a real generic observation snapshot");
	if (!snapshot)
		return;
	r = pci_function_get_ready(test->owner, &function_test_driver,
				   PCI_FUNCTION_OWNER, &connection);
	function_check(test, !r && connection && pci_function_dma_device(connection) == test->dma,
		       "ready lookup within its snapshot returns original DMA context");
	r = pci_function_get_ready(test->owner, &function_test_wrong_driver,
				   PCI_FUNCTION_OWNER, &wrong);
	function_check(test, r && !wrong, "a foreign descriptor cannot acquire owner private data");
	r = pci_function_get_ready(test->owner, &function_test_driver,
				   (enum pci_function_role)1, &wrong);
	function_check(test, r && !wrong, "an unsupported role cannot acquire the owner");
	function_check(test, pci_unregister_host_bridge(&test->host) == EBUSY &&
		       test->writes == writes,
		       "snapshot blocks cleanup without configuration writes");
	device_snapshot_release(snapshot);
	/* Hold the reference without dereferencing it to test the independent gate. */
	function_check(test, pci_unregister_host_bridge(&test->host) == EBUSY &&
		       test->registered && test->endpoint->driver && test->owner->parent &&
		       test->writes == writes,
		       "a typed reference blocks PCI cleanup before configuration writes");
	if (connection)
		pci_function_put(connection);
}

static void function_test_failed(struct function_test_fixture *test)
{
	pci_function_owner *connection = NULL;
	device *saved = test->owner;
	unsigned int writes = test->writes;
	int r;

	function_check(test, saved && saved->status == DEVICE_FAILED && test->probes == 1 &&
		       test->endpoint->driver && pci_dma_device(test->endpoint) == test->dma,
		       "backend probe failure retains PCI ownership and original DMA context");
	if (!saved)
		return;
	r = pci_function_get_ready(saved, &function_test_driver, PCI_FUNCTION_OWNER, &connection);
	function_check(test, r && !connection, "failed backend does not expose a ready owner");
	if (test->mode != FUNCTION_RETAIN) {
		function_check(test, !saved->remove_pending && !test->owned,
			       "ordinary prepare failure needs no retained rollback");
		return;
	}
	function_check(test, saved->remove_pending && test->owned,
		       "failed prepare explicitly retains its RAM ownership");
	test->remove_error = EBUSY;
	function_check(test, pci_unregister_host_bridge(&test->host) == EBUSY &&
		       test->endpoint->driver && !test->endpoint->removed &&
		       pci_dma_device(test->endpoint) == test->dma && test->writes == writes,
		       "checked remove failure preserves the PCI binding before configuration writes");
	function_check(test, test->removes == 1 && saved->unregistering &&
		       saved->remove_pending && saved->parent == test->parent &&
		       device_find_by_id(saved->id) != saved &&
		       device_find_by_node(test->tree, test->function_node) != saved &&
		       !list_lookup_data(test->parent->children, saved),
		       "failed unregister retains a saved pointer after both registry unpublishes");
	test->remove_error = 0;
	function_check(test, !pci_unregister_host_bridge(&test->host),
		       "retry removes the same unpublished owner");
	if (!test->host.root_bus)
		test->registered = false;
	function_check(test, test->removes == 2 && !test->owned && !saved->parent &&
		       !saved->unregistering && saved->status == DEVICE_STOPPED,
		       "saved-pointer retry finishes cleanup without recreating an owner");
	r = pci_function_get_ready(saved, &function_test_driver, PCI_FUNCTION_OWNER, &connection);
	function_check(test, r && !connection,
		       "retired generic pointers cannot reacquire typed ownership");
}

static void function_test_unregister_deferred(struct function_test_fixture *test)
{
	device *saved = test->owner;
	unsigned int writes = test->writes;
	int r;

	function_check(test, saved && saved->status == DEVICE_DEFERRED &&
		       saved->parent == test->parent && test->parent->status == DEVICE_STARTED &&
		       !test->probes && !test->removes,
		       "unactivated generic owner stays deferred after its host starts");
	if (!saved)
		return;
	r = device_unregister(saved);
	function_check(test, !r && saved->status == DEVICE_STOPPED && !saved->parent &&
		       !saved->unregistering && !test->probes && !test->removes &&
		       !device_find_by_id(saved->id) &&
		       !device_find_by_node(test->tree, test->function_node),
		       "direct unregister removes an unactivated owner without a backend callback");
	r = driver_call_probe(saved);
	function_check(test, r && saved->status == DEVICE_STOPPED && !test->probes &&
		       !test->removes && test->writes == writes,
		       "admission rejects the unpublished owner before generic probe changes its state");
	function_check(test, test->endpoint->driver &&
		       pci_dma_device(test->endpoint) == test->dma,
		       "rejected stale probe preserves the original PCI binding and DMA identity");
	r = pci_unregister_host_bridge(&test->host);
	function_check(test, !r && !test->host.root_bus && !test->probes && !test->removes,
		       "PCI quiesce cleans a directly unregistered stopped owner");
	if (!r)
		test->registered = false;
}

static void function_test_removed(struct function_test_fixture *test)
{
	device *saved = test->owner;
	unsigned int writes = test->writes;
	int r;

	function_check(test, saved->status == DEVICE_STARTED && test->probes == 1,
		       "direct-remove case begins with one successful real prepare");
	r = driver_call_remove(saved);
	function_check(test, !r && saved->status == DEVICE_STOPPED && test->removes == 1 &&
		       !saved->remove_pending && !saved->unregistering &&
		       saved->parent == test->parent && device_find_by_id(saved->id) == saved &&
		       device_find_by_node(test->tree, test->function_node) == saved,
		       "successful direct remove stops the backend while registry ownership remains");
	r = driver_call_probe(saved);
	function_check(test, r && saved->status == DEVICE_STOPPED && test->probes == 1 &&
		       test->removes == 1 && test->writes == writes,
		       "admission rejects a quiescing published owner without another prepare");
	function_check(test, test->endpoint->driver &&
		       pci_dma_device(test->endpoint) == test->dma,
		       "rejected reprobe leaves PCI and DMA ownership for checked quiesce");
	r = pci_unregister_host_bridge(&test->host);
	function_check(test, !r && !test->host.root_bus && !saved->parent &&
		       test->probes == 1 && test->removes == 1,
		       "PCI quiesce unregisters the stopped owner without repeating remove");
	if (!r)
		test->registered = false;
}

static void function_test_mac(struct function_test_fixture *test)
{
	device *mac = pci_function_child_device(test->children[1]);
	device *gpio = pci_function_child_device(test->children[0]);
	pci_function_child *reference = NULL, *denied = NULL;
	device_snapshot *snapshot;
	int r;

	function_check(
		test,
		mac && gpio && mac != gpio &&
			!strncmp(mac->id, "pci-mac-", 8) &&
			!strncmp(gpio->id, "pci-gpio-", 9) &&
			device_find_by_id(mac->id) == mac &&
			device_find_by_id(gpio->id) == gpio,
		"MAC and GPIO have distinct canonical IDs on the same function");
	if (!mac || !gpio)
		return;
	if (test->mode == FUNCTION_MAC_DEFER) {
		function_check(
			test,
			mac->status == DEVICE_DEFERRED &&
				gpio->status == DEVICE_STARTED &&
				!test->child_owned[1],
			"a deferred MAC does not block independent GPIO activation");
		test->child_probe_error = 0;
		r = pci_function_probe_pending(&function_test_driver);
		function_check(
			test,
			!r && mac->status == DEVICE_STARTED &&
				test->child_probes[1] == 2 &&
				test->child_probes[0] == 1,
			"retry starts the same MAC child without reprobe of its GPIO sibling");
	}
	if (test->mode == FUNCTION_MAC_REFERENCE) {
		snapshot = device_snapshot_take();
		function_check(test, snapshot,
			       "snapshot protects MAC ready lookup");
		if (!snapshot)
			return;
		r = pci_function_child_get_ready(test->owner,
						 &function_test_driver,
						 &function_mac_driver,
						 PCI_FUNCTION_MAC, &reference);
		function_check(
			test, !r && reference == test->children[1],
			"ready lookup resolves the exact MAC descriptor and role");
		device_snapshot_release(snapshot);
		r = pci_unregister_host_bridge(&test->host);
		function_check(
			test,
			r == EBUSY && !test->removes && test->child_owned[1],
			"counted MAC reference retains parent and hardware cleanup admission");
		r = pci_function_child_get_ready(test->owner,
						 &function_test_driver,
						 &function_mac_driver,
						 PCI_FUNCTION_MAC, &denied);
		function_check(test, r && !denied,
			       "draining MAC refuses new ready references");
		pci_function_child_put(reference);
	} else {
		test->child_remove_error = ETIMEDOUT;
		r = pci_unregister_host_bridge(&test->host);
		function_check(
			test,
			r == ETIMEDOUT && !test->removes &&
				test->child_owned[1] && mac->remove_pending &&
				pci_dma_device(test->endpoint) == test->dma,
			"failed MAC stop retains its parent, DMA identity and original child");
		test->child_remove_error = 0;
	}
	r = pci_unregister_host_bridge(&test->host);
	function_check(
		test,
		!r && !test->child_owned[0] && !test->child_owned[1] &&
			test->removes == 1 && test->child_removes[0] == 1,
		"same-pointer MAC retry retires each GPIO sibling and parent exactly once");
	if (!r)
		test->registered = false;
}

static int function_test_run(enum function_test_mode mode)
{
	struct function_test_fixture *test = &function_fixtures[mode];
	bool driver_registered = false;
	unsigned int failures;
	int r, cleanup;

	if (test->registered || test->parent)
		return EBUSY;
	test->mode = mode;
	test->owner = NULL;
	test->endpoint = NULL;
	test->dma = NULL;
	test->probes = 0;
	test->removes = 0;
	test->writes = 0;
	test->checks = 0;
	test->failures = 0;
	test->host_probing = false;
	test->parent_deferred = false;
	test->owned = false;
	test->prepare_error = mode == FUNCTION_FAIL || mode == FUNCTION_RETAIN ? EIO :
		mode == FUNCTION_DEFER ? EPROBE_DEFER : 0;
	test->remove_error = 0;
	test->child_probe_error = mode == FUNCTION_MAC_DEFER ? EPROBE_DEFER : 0;
	if (mode == FUNCTION_EARLY || mode == FUNCTION_UNREGISTER_DEFERRED) {
		r = pci_function_driver_register(&function_test_driver);
		if (r)
			return r;
		driver_registered = true;
	}
	r = function_test_start(test);
	if (r)
		goto out;
	if (mode == FUNCTION_UNREGISTER_DEFERRED) {
		function_test_unregister_deferred(test);
		goto out;
	}
	if (mode == FUNCTION_EARLY) {
		function_check(test, test->host_probing && test->parent_deferred &&
			       test->parent->status == DEVICE_STARTED && !test->probes,
			       "host PROBING defers backend until the real host callback returns");
		r = pci_function_probe_pending(&function_test_driver);
		if (r)
			goto out;
	} else {
		function_check(test, !test->endpoint->driver && !test->probes,
			       "late registration begins with an unbound RAM endpoint");
		r = pci_function_driver_register(&function_test_driver);
		if (r)
			goto out;
		driver_registered = true;
	}
	function_check(test, pci_function_driver_register(&function_test_driver) == EEXIST,
		       "duplicate descriptor registration cannot duplicate the function owner");
	if (mode == FUNCTION_DISABLED || mode == FUNCTION_BAD_NODE) {
		function_check(test, !test->endpoint->driver && !test->owner && !test->probes &&
			       !device_find_by_node(test->tree, test->function_node),
			       "disabled or malformed function OF fails before owner publication");
		goto out;
	}
	function_test_identity(test);
	if (!test->owner) {
		r = EIO;
		goto out;
	}
	if (mode >= FUNCTION_MAC_READY) {
		function_test_mac(test);
	} else if (mode == FUNCTION_FAIL || mode == FUNCTION_RETAIN) {
		function_test_failed(test);
	} else if (mode == FUNCTION_DEFER) {
		function_check(test, test->owner->status == DEVICE_DEFERRED &&
			       !test->owner->remove_pending && test->probes == 1 &&
			       test->endpoint->driver,
			       "generic defer keeps the PCI publication without claiming readiness");
		test->prepare_error = 0;
		r = pci_function_probe_pending(&function_test_driver);
		function_check(test, !r && test->owner->status == DEVICE_STARTED &&
			       test->probes == 2,
			       "pending retry executes the actual generic backend again");
	} else if (mode == FUNCTION_REMOVE_READY) {
		function_test_removed(test);
	} else {
		function_test_ready(test);
	}
out:
	cleanup = function_test_stop(test);
	if (driver_registered) {
		int unregister = pci_function_driver_unregister(&function_test_driver);

		if (!cleanup)
			cleanup = unregister;
	}
	failures = test->failures;
	if (r || cleanup || failures)
		log_error("function self-test mode %u: result=%d cleanup=%d failures=%u",
			  mode, r, cleanup, failures);
	if (!r && !cleanup && !failures)
		log_debug("PCI function RAM mode %u: %u checks passed", mode, test->checks);
	return cleanup ? cleanup : r ? r : failures ? EIO : 0;
}

static unsigned int function_client_checks;

static int function_client_check(device *owner)
{
	(void)owner;
	function_client_checks++;
	return 0;
}

static const driver function_checked_driver = {
	.id = "pci-function-test-checked-owner",
	.type = DRIVER_GENERIC,
	.probe = function_test_prepare,
	.probe_check = function_client_check,
};

static const struct pci_function_driver function_checked_descriptor = {
	.owner_driver = &function_checked_driver,
	.id_table = function_test_ids,
};

int pci_function_selftest(void)
{
	static const struct pci_function_driver bad_driver;

	if (pci_function_driver_register(&bad_driver) != EINVAL)
		return EIO;
	if (pci_function_driver_register(&function_checked_descriptor) != EINVAL ||
	    function_client_checks)
		return EIO;
	for (unsigned int i = 0; i < FUNCTION_TEST_MODES; i++) {
		int r = function_test_run(i);

		if (r)
			return r;
	}
	log_info("PCI function ownership RAM self-test: all checks passed");
	return 0;
}

REGISTER_DRIVER_SELFTEST(pci_function, "pci-function", "PCI function ownership RAM self test",
			 pci_function_selftest, SELFTEST_DEFAULT);
