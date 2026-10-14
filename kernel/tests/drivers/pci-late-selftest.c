// SPDX-License-Identifier: LGPL-3.0-or-later
/* RAM configuration callbacks for endpoints visible after bridge finalization. */
#define TAG "pci-late-test"
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>
#include <kernel/pci/pci.h>
#include "../../drivers/pci/pci-internal.h"
#include "pci-selftest.h"

struct late_test_function {
	uint32_t id, command, bus_word;
	uint16_t flags, link;
	uint8_t bus, devfn;
	bool bridge, multi;
};

static struct {
	pci_host_bridge host;
	struct late_test_function functions[8];
	uint64_t storage[256];
	fdt tree;
	device *owner;
	int node;
	unsigned int writes;
	bool registered, initial_absent, initial_zero;
} late_test;

static struct late_test_function *late_test_find(uint8_t bus, uint8_t devfn)
{
	for (unsigned int i = 0; i < ARRAY_SIZE(late_test.functions); i++)
		if (late_test.functions[i].bus == bus && late_test.functions[i].devfn == devfn)
			return &late_test.functions[i];
	return NULL;
}

static uint32_t late_test_dword(struct late_test_function *fn, unsigned int where)
{
	switch (where) {
	case 0:
		return fn->id;
	case 4:
		return fn->command | (fn->bridge ? PCI_STATUS_CAP_LIST << 16 : 0);
	case 8:
		return fn->bridge ? 0x06040001U : 0xff000001U;
	case 0xc:
		return ((fn->bridge ? 1U : 0U) | (fn->multi ? PCI_HEADER_TYPE_MULTI : 0)) << 16;
	case 0x18:
		return fn->bridge ? fn->bus_word : 0;
	case 0x34:
		return fn->bridge ? 0x80 : 0;
	case 0x80:
		return PCI_CAP_ID_EXP | ((uint32_t)fn->flags << 16);
	case 0x8c:
		return PCI_EXP_LNKCAP_DLLLARC | 0x43U;
	case 0x90:
		return (uint32_t)fn->link << 16;
	default:
		return 0;
	}
}

static int late_test_read(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
			  unsigned int where, unsigned int size, uint32_t *value)
{
	struct late_test_function *fn = late_test_find(bus, devfn);

	if (host != &late_test.host || where + size > PCI_CFG_SPACE_SIZE)
		return EINVAL;
	*value = UINT32_MAX;
	if (fn) {
		*value = late_test_dword(fn, where & ~3U) >> (8 * (where & 3U));
		if (size < 4)
			*value &= (1U << (size * 8)) - 1U;
	}
	if (bus == 5 && !devfn && !where && !late_test.functions[4].bus_word) {
		*value = UINT32_MAX;
		late_test.initial_absent = true;
	}
	return 0;
}

static int late_test_write(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
			   unsigned int where, unsigned int size, uint32_t value)
{
	struct late_test_function *fn = late_test_find(bus, devfn);
	uint32_t mask;

	if (host != &late_test.host || where + size > PCI_CFG_SPACE_SIZE)
		return EINVAL;
	if (!fn)
		return 0;
	if (where == PCI_COMMAND && size == 2)
		fn->command = value;
	if (!fn->bridge || where < PCI_PRIMARY_BUS || where + size > PCI_PRIMARY_BUS + 4)
		return 0;
	if (size == 4)
		late_test.writes++;
	if (fn == &late_test.functions[4] && size == 4 && ((value >> 16) & 255U) == 255U) {
		fn->bus_word = 0;
		late_test.initial_zero = true;
		return 0;
	}
	mask = size == 4 ? UINT32_MAX : (1U << (size * 8)) - 1U;
	mask <<= 8 * (where & 3U);
	fn->bus_word = (fn->bus_word & ~mask) | ((value << (8 * (where & 3U))) & mask);
	return 0;
}

static int late_test_probe(device *owner)
{
	int r = EEXIST;

	if (owner->status != DEVICE_PROBING ||
	    device_find_by_node(late_test.tree, late_test.node) != owner)
		return EINVAL;
	late_test.host.dev = owner;
	for (unsigned int domain = 0xfff0U; domain <= 0xffffU && r == EEXIST; domain++) {
		late_test.host.domain.number = domain;
		r = pci_register_host_bridge(&late_test.host);
	}
	late_test.registered = !r || pci_host_registration_pending(&late_test.host);
	if (r && late_test.registered)
		owner->remove_pending = true;
	return r;
}

static int late_test_remove(device *owner)
{
	int r = 0;

	if (owner != late_test.owner)
		return EINVAL;
	if (late_test.registered) {
		r = pci_unregister_host_bridge(&late_test.host);
		if (!r)
			late_test.registered = false;
	}
	return r;
}

static const driver late_test_driver = {
	.id = "pci-late-test-host",
	.name = "PCI endpoint discovery self test",
	.type = DRIVER_BUS,
	.probe = late_test_probe,
	.remove = late_test_remove,
};

static int late_test_dispose(void)
{
	int r;

	if (!late_test.owner)
		return 0;
	if (late_test.owner->parent || late_test.owner->unregistering) {
		r = device_unregister(late_test.owner);
		if (r)
			return r;
	}
	device_mem_free_all(late_test.owner);
	free(late_test.owner);
	late_test.owner = NULL;
	late_test.host.dev = NULL;
	return 0;
}

int pci_late_endpoints_selftest(void)
{
	unsigned int functions = 0, found = 0, buses = 0;
	int r, cleanup;

	if (late_test_dispose())
		return EBUSY;
	/* Retired PCI objects keep borrowed OF metadata after removal. */
	if (!late_test.tree) {
		late_test.tree = late_test.storage;
		if (fdt_create_empty_tree(late_test.tree, sizeof(late_test.storage)) ||
		    fdt_add_subnode(late_test.tree, 0, "host") < 0) {
			late_test.tree = NULL;
			return EIO;
		}
		late_test.node = fdt_path_offset(late_test.tree, "/host");
	}
	memzero(&late_test.host, sizeof(late_test.host));
	late_test.registered = false;
	late_test.initial_absent = false;
	late_test.initial_zero = false;
	late_test.writes = 0;
	for (unsigned int i = 0; i < ARRAY_SIZE(late_test.functions); i++) {
		struct late_test_function *fn = &late_test.functions[i];
		unsigned int bus = i < 2 ? i : i < 5 ? 2 : i == 5 ? 4 : 5;
		unsigned int secondary = i < 5 ? i + 1 : 0;

		*fn = (struct late_test_function) {
			.bus = bus, .devfn = i < 2 ? 0 : i < 5 ? PCI_DEVFN(i - 1, 0) : i == 7,
			.bridge = i < 5, .multi = i == 6, .command = 7,
			.id = ((0x7000U + i) << 16) | 0xfffeU,
			.bus_word = bus | (secondary << 8) | (secondary << 16),
			.flags = (i == 0 ? PCI_EXP_TYPE_ROOT_PORT : i == 1 ? 5 :
				  PCI_EXP_TYPE_DOWNSTREAM) << 4,
			.link = i == 2 ? 0x43 : PCI_EXP_LNKSTA_DLLLA | 0x43,
		};
	}
	late_test.host.ops = (struct pci_ops) {.read = late_test_read, .write = late_test_write};
	late_test.host.bus_end = 5;
	late_test.host.of_fdt = late_test.tree;
	late_test.host.of_node = late_test.node;
	late_test.owner = device_create_by_driver(&late_test_driver);
	if (!late_test.owner)
		return ENOMEM;
	strlcpy(late_test.owner->id, "pci-late-test-host", sizeof(late_test.owner->id));
	late_test.owner->of = (of_node) {.fdt = &late_test.tree, .node = late_test.node};
	r = device_register(drv_system, late_test.owner);
	if (!r)
		r = driver_call_probe(late_test.owner);
	if (r)
		goto out;
	for (struct pci_bus *bus = late_test.host.domain.buses; bus; bus = bus->next) {
		buses++;
		for (struct pci_dev *dev = bus->devices; dev; dev = dev->next) {
			functions++;
			if (bus->number == 5 && dev->devfn < 2 && dev->dev &&
			    dev->header_type == PCI_HEADER_TYPE_NORMAL &&
			    dev->dev->dma_requester_id == 0x500U + dev->devfn &&
			    dev->dev->dma_requester_valid &&
			    of_node_get_fdt(&dev->dev->of) == late_test.tree &&
			    dev->dev->of.node == late_test.node)
				found++;
		}
	}
	if (functions != 8 || found != 2 || buses != 6 || late_test.writes != 10 ||
	    !late_test.initial_absent || !late_test.initial_zero ||
	    late_test.host.registering || late_test.host.endpoint_scan_active ||
	    late_test.host.scan_users)
		r = EIO;
out:
	cleanup = late_test_dispose();
	if (r || cleanup)
		log_error("PCI endpoint self-test failed: result=%d cleanup=%d", r, cleanup);
	return cleanup ? cleanup : r;
}
