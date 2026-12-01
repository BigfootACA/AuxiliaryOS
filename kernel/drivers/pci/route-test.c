// SPDX-License-Identifier: LGPL-3.0-or-later
/* Explicitly enabled, reversible standard bridge routing experiment. */

#define TAG "pci-route-test"
#include <defines.h>
#include <assert.h>
#include <stddef.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <kernel/core/fdt.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/of.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>
#include <kernel/core/spinlock.h>
#include <kernel/core/device-handoff.h>
#include <kernel/soc/dma.h>
#include <kernel/time/timer.h>
#include "pci-internal.h"

#define PCI_ROUTE_DEVICES 64U
#define PCI_ROUTE_CANDIDATES 8U
#define PCI_ROUTE_BRIDGES 4U
#define PCI_ROUTE_EVENTS 80U
#define PCI_ROUTE_SUBORDINATE 0x1aU
#define PCI_ROUTE_LINK_STATUS 0x12U

static_assert(PCI_ROUTE_CANDIDATES * 4U + PCI_ROUTE_BRIDGES * 11U <=
	      PCI_ROUTE_EVENTS, "PCI route event budget");

enum pci_route_phase {
	PCI_ROUTE_SELECT_FLAGS = 1,
	PCI_ROUTE_SELECT_CAPABILITY,
	PCI_ROUTE_SELECT_LINK,
	PCI_ROUTE_SELECT_VENDOR,
	PCI_ROUTE_SAVE_BUS,
	PCI_ROUTE_A_VENDOR,
	PCI_ROUTE_CONTROL_WRITE,
	PCI_ROUTE_CONTROL_BUS,
	PCI_ROUTE_CONTROL_VENDOR,
	PCI_ROUTE_WIDE_WRITE,
	PCI_ROUTE_WIDE_BUS,
	PCI_ROUTE_WIDE_VENDOR,
	PCI_ROUTE_RESTORE_WRITE,
	PCI_ROUTE_RESTORE_BUS,
	PCI_ROUTE_RESTORE_VENDOR,
};

struct pci_route_event {
	uint64_t milliseconds;
	uint32_t raw;
	int result;
	uint16_t domain;
	uint16_t offset;
	uint8_t bus;
	uint8_t devfn;
	uint8_t size;
	uint8_t phase;
};

struct pci_route_log {
	struct pci_route_event events[PCI_ROUTE_EVENTS];
	uint64_t started;
	unsigned int count;
	bool overflow;
};

struct pci_route_bridge {
	pci_dev *dev;
	uint32_t original;
};

static spinlock pci_route_lock = spinlock_initiator;
static bool pci_route_claimed;

static bool pci_route_enabled(void)
{
	const char *line;
	char option[16];
	ssize_t offset = cmdline_lookup("pci_rt");

	if (offset < 0)
		return false;
	line = cmdline_get();
	if (!line)
		return false;
	if (line[offset + sizeof("pci_rt") - 1U] != '=')
		return true;
	return cmdline_get_value(option, sizeof(option), "pci_rt") &&
		string_is_true(option);
}

static int pci_route_error(int r)
{
	return r < 0 ? -r : r;
}

static bool pci_route_vendor_valid(uint32_t value)
{
	unsigned int vendor = value & 0xffffU;

	return vendor && vendor != 0xffffU && vendor != 1U;
}

static int pci_route_access(struct pci_route_log *log, pci_bus *bus,
			    uint8_t devfn, unsigned int offset, unsigned int size,
			    unsigned int phase, bool write, uint32_t *value)
{
	struct pci_route_event *event = NULL;
	uint64_t milliseconds = timer_read_milliseconds() - log->started;
	int r;

	if (log->count < PCI_ROUTE_EVENTS)
		event = &log->events[log->count++];
	else
		log->overflow = true;
	/* Trace exhaustion must never suppress a restoration access. */
	if (write)
		r = pci_bus_write_config(bus, devfn, offset, size, *value);
	else
		r = pci_bus_read_config(bus, devfn, offset, size, value);
	if (event)
		*event = (struct pci_route_event) {
			.milliseconds = milliseconds,
			.raw = *value,
			.result = r,
			.domain = bus->domain->number,
			.offset = offset,
			.bus = bus->number,
			.devfn = devfn,
			.size = size,
			.phase = phase,
		};
	if (r)
		return pci_route_error(r);
	return log->overflow ? EOVERFLOW : 0;
}

static int pci_route_vendor(struct pci_route_log *log, pci_bus *bus,
			    unsigned int phase, uint32_t *value)
{
	return pci_route_access(log, bus, PCI_DEVFN(0, 0), PCI_VENDOR_ID, 4,
				phase, false, value);
}

static int pci_route_bus(struct pci_route_log *log, pci_dev *dev,
			 unsigned int phase, uint32_t *value)
{
	return pci_route_access(log, dev->bus, dev->devfn, PCI_PRIMARY_BUS, 4,
				phase, false, value);
}

static int pci_route_write(struct pci_route_log *log, pci_dev *dev,
			   unsigned int phase, uint8_t subordinate)
{
	uint32_t value = subordinate;

	return pci_route_access(log, dev->bus, dev->devfn,
				PCI_ROUTE_SUBORDINATE, 1, phase, true, &value);
}

static bool pci_route_quiet(pci_host_bridge *host)
{
	pci_dev *devices[PCI_ROUTE_DEVICES];
	device *owner = host ? host->dev : NULL;
	size_t count;
	fdt tree;

	if (!owner || !owner->driver || owner->status != DEVICE_PROBING ||
	    owner->unregistering || owner->remove_pending)
		return false;
	tree = of_node_get_fdt(&owner->of);
	if (!tree || host->of_fdt != tree || host->of_node != owner->of.node ||
	    device_find_by_node(tree, owner->of.node) != owner)
		return false;
	if (pci_handoff_snapshot(devices, PCI_ROUTE_DEVICES, &count))
		return false;
	for (size_t i = 0; i < count; i++) {
		if (devices[i]->driver || devices[i]->removed ||
		    (devices[i]->dev && dma_device_has_mappings(devices[i]->dev)))
			return false;
	}
	return true;
}

static int pci_route_transaction(struct pci_route_log *log, pci_bus *target,
				 struct pci_route_bridge *bridge, uint8_t limit,
				 uint32_t selected_vendor)
{
	uint32_t before, value = UINT32_MAX, restored = UINT32_MAX;
	int r, restore_write, restore_read, restore_vendor;

	r = pci_route_vendor(log, target, PCI_ROUTE_A_VENDOR, &before);
	if (r || !pci_route_vendor_valid(before))
		return r ?: ENODEV;
	if (before != selected_vendor)
		return EIO;
	/* Even a failed write can have reached the bridge. Always restore it. */
	r = pci_route_write(log, bridge->dev, PCI_ROUTE_CONTROL_WRITE,
			    bridge->original >> 16);
	if (r)
		goto restore;
	r = pci_route_bus(log, bridge->dev, PCI_ROUTE_CONTROL_BUS, &value);
	if (r || value != bridge->original) {
		r = r ?: EIO;
		goto restore;
	}
	r = pci_route_vendor(log, target, PCI_ROUTE_CONTROL_VENDOR, &value);
	if (r || value != before) {
		r = r ?: EIO;
		goto restore;
	}
	r = pci_route_write(log, bridge->dev, PCI_ROUTE_WIDE_WRITE, limit);
	if (r)
		goto restore;
	r = pci_route_bus(log, bridge->dev, PCI_ROUTE_WIDE_BUS, &value);
	if (r || value != ((bridge->original & 0xff00ffffU) |
			   ((uint32_t)limit << 16))) {
		r = r ?: EIO;
		goto restore;
	}
	r = pci_route_vendor(log, target, PCI_ROUTE_WIDE_VENDOR, &value);
restore:
	restore_write = pci_route_write(log, bridge->dev, PCI_ROUTE_RESTORE_WRITE,
					bridge->original >> 16);
	restore_read = pci_route_bus(log, bridge->dev, PCI_ROUTE_RESTORE_BUS,
				     &restored);
	restore_vendor = pci_route_vendor(log, target, PCI_ROUTE_RESTORE_VENDOR,
					  &value);
	if (restore_write || restore_read || restore_vendor)
		return restore_write ?: restore_read ?: restore_vendor;
	if (restored != bridge->original || value != before)
		return EIO;
	return r;
}

int pci_route_test(pci_host_bridge *host)
{
	struct pci_route_log log = {0};
	struct pci_route_bridge bridges[PCI_ROUTE_BRIDGES];
	pci_bus *target = NULL, *bus;
	unsigned int checked = 0, depth = 0;
	uint32_t value, selected_vendor = UINT32_MAX;
	int saved_errno = errno;
	int r = 0;
	bool claimed;

	if (!pci_route_enabled())
		goto out;
	if (!host || !host->root_bus || host->domain.host != host ||
	    !pci_host_registration_pending(host) ||
	    !timer_is_initialized() || !pci_scan_observation_complete() ||
	    !pci_route_quiet(host))
		goto out;
	spinlock_lock(&pci_route_lock);
	claimed = pci_route_claimed;
	spinlock_unlock(&pci_route_lock);
	if (claimed)
		goto out;
	r = device_handoff_mutation_begin();
	if (r)
		goto out;
	log.started = timer_read_milliseconds();
	for (bus = host->domain.buses; bus; bus = bus->next) {
		pci_dev *dev = bus->self;

		if (bus->domain != &host->domain || !bus->parent || !dev ||
		    dev->bus != bus->parent || bus->devices || dev->removed ||
		    dev->header_type != PCI_HEADER_TYPE_BRIDGE ||
		    (dev->class >> 8) != PCI_CLASS_BRIDGE_PCI ||
		    dev->pcie_cap < 0x40U || (dev->pcie_cap & 3U) ||
		    dev->pcie_cap > PCI_CFG_SPACE_SIZE - PCI_ROUTE_LINK_STATUS - 2U)
			continue;
		if (checked++ == PCI_ROUTE_CANDIDATES)
			break;
		r = pci_route_access(&log, dev->bus, dev->devfn,
				     dev->pcie_cap + PCI_EXP_FLAGS, 2,
				     PCI_ROUTE_SELECT_FLAGS, false, &value);
		if (r)
			goto end;
		value = (value & PCI_EXP_FLAGS_TYPE) >> 4;
		if (value != PCI_EXP_TYPE_ROOT_PORT && value != PCI_EXP_TYPE_DOWNSTREAM)
			continue;
		r = pci_route_access(&log, dev->bus, dev->devfn,
				     dev->pcie_cap + PCI_EXP_LNKCAP, 4,
				     PCI_ROUTE_SELECT_CAPABILITY, false, &value);
		if (r)
			goto end;
		if (!(value & PCI_EXP_LNKCAP_DLLLARC))
			continue;
		r = pci_route_access(&log, dev->bus, dev->devfn,
				     dev->pcie_cap + PCI_ROUTE_LINK_STATUS, 2,
				     PCI_ROUTE_SELECT_LINK, false, &value);
		if (r)
			goto end;
		if (!(value & PCI_EXP_LNKSTA_DLLLA))
			continue;
		r = pci_route_vendor(&log, bus, PCI_ROUTE_SELECT_VENDOR, &value);
		if (r)
			goto end;
		if (pci_route_vendor_valid(value)) {
			target = bus;
			selected_vendor = value;
			break;
		}
	}
	if (!target)
		goto end;
	bus = target;
	while (bus != host->root_bus) {
		pci_dev *dev = bus->self;

		if (depth == PCI_ROUTE_BRIDGES || !bus->parent || !dev ||
		    bus->domain != &host->domain || dev->bus != bus->parent ||
		    dev->removed || dev->header_type != PCI_HEADER_TYPE_BRIDGE ||
		    (dev->class >> 8) != PCI_CLASS_BRIDGE_PCI) {
			r = EINVAL;
			goto end;
		}
		r = pci_route_bus(&log, dev, PCI_ROUTE_SAVE_BUS, &value);
		if (r)
			goto end;
		if ((value & 0xffU) != dev->bus->number ||
		    ((value >> 8) & 0xffU) != bus->number ||
		    bus->number <= dev->bus->number ||
		    ((value >> 16) & 0xffU) < bus->number ||
		    ((value >> 16) & 0xffU) > host->bus_end) {
			r = EINVAL;
			goto end;
		}
		bridges[depth++] = (struct pci_route_bridge) {dev, value};
		bus = bus->parent;
	}
	if (!depth || !pci_route_quiet(host))
		goto end;
	if (log.count + depth * 10U > PCI_ROUTE_EVENTS) {
		r = EOVERFLOW;
		goto end;
	}
	spinlock_lock(&pci_route_lock);
	claimed = pci_route_claimed;
	pci_route_claimed = true;
	spinlock_unlock(&pci_route_lock);
	if (claimed)
		goto end;
	for (unsigned int i = 0; i < depth; i++) {
		r = pci_route_transaction(&log, target, &bridges[i], host->bus_end,
					  selected_vendor);
		if (r)
			break;
	}
end:
	device_handoff_mutation_end();
	log_debug("PCI route-test records=%u bridges=%u result=%d overflow=%u",
		 log.count, depth, r, log.overflow);
	for (unsigned int i = 0; i < log.count; i++) {
		struct pci_route_event *event = &log.events[i];

		log_debug("PCI route-test order=%u phase=%u %04x:%02x:%02x.%u"
			 " offset=%#x size=%u at-ms=%" FMT_U64 " ret=%d raw=%#x",
			 i, event->phase, event->domain, event->bus,
			 PCI_SLOT(event->devfn), PCI_FUNC(event->devfn),
			 event->offset, event->size, event->milliseconds,
			 event->result, event->raw);
	}
out:
	errno = saved_errno;
	return pci_route_error(r);
}
