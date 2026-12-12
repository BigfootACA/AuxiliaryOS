/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * PCI bus and function enumeration
 */

#define TAG "pci-probe"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/iommu.h>
#include<kernel/mm/numa.h>
#include<kernel/ns/capable.h>
#include<kernel/pci/pci.h>
#include <kernel/pci/pwrctrl.h>
#include"pci-internal.h"
#include<kernel/core/device-handoff.h>
#include <kernel/core/boot-trace.h>
#include <kernel/core/kernel.h>
#include <kernel/time/timer.h>
#include <kernel/core/cmdline.h>

#define PCI_ENUM_TRACE_LIMIT 32U

enum pci_enum_phase {
	PCI_ENUM_VENDOR = 1,
	PCI_ENUM_SETUP_ALLOC,
	PCI_ENUM_SETUP_ID,
	PCI_ENUM_SETUP_CLASS,
	PCI_ENUM_SETUP_HEADER,
	PCI_ENUM_SETUP_BARS,
	PCI_ENUM_SETUP_ENDPOINT,
	PCI_ENUM_SETUP_OK,
	PCI_ENUM_BRIDGE_BUS,
	PCI_ENUM_BRIDGE_WRITE,
	PCI_ENUM_BRIDGE_ALLOC,
	PCI_ENUM_BRIDGE_SCAN,
	PCI_ENUM_ROOT_DONE,
	PCI_ENUM_SLOT_HEADER,
	PCI_ENUM_RRS_CONFIG,
	PCI_ENUM_RRS_RESULT,
	PCI_ENUM_BRIDGE_READY,
	PCI_ENUM_RESET_VENDOR,
};

struct pci_enum_event {
	uint16_t domain;
	uint8_t bus;
	uint8_t devfn;
	unsigned int phase;
	int error;
	uint32_t raw;
	uint32_t detail;
};

static struct pci_enum_event pci_enum_events[PCI_ENUM_TRACE_LIMIT];
static spinlock pci_enum_lock = spinlock_initiator;
static unsigned int pci_enum_count, pci_enum_printed, pci_enum_active;
static unsigned int pci_enum_filtered, pci_enum_dropped;
static bool pci_enum_flushing;

static bool pci_enum_enabled(void)
{
	uintptr_t base;
	size_t size;
	int saved_errno = errno;
	bool enabled = boot_trace_get_range(&base, &size);

	errno = saved_errno;
	return enabled;
}

static bool pci_enum_begin(void)
{
	int saved_errno = errno;

	if (!pci_enum_enabled())
		return false;
	spinlock_lock(&pci_enum_lock);
	pci_enum_active++;
	spinlock_unlock(&pci_enum_lock);
	errno = saved_errno;
	return true;
}

static void pci_enum_record(pci_bus *bus, uint8_t devfn, unsigned int phase,
			    int error, uint32_t raw, uint32_t detail)
{
	struct pci_enum_event event;
	int saved_errno = errno;

	if (!pci_enum_enabled())
		return;
	if (phase == PCI_ENUM_VENDOR && devfn != PCI_DEVFN(0, 0) &&
	    (error || !(raw & 0xffffU) || (raw & 0xffffU) == 0xffffU)) {
		spinlock_lock(&pci_enum_lock);
		if (pci_enum_filtered != UINT_MAX)
			pci_enum_filtered++;
		spinlock_unlock(&pci_enum_lock);
		goto out;
	}
	event = (struct pci_enum_event) {
		.domain = bus->domain->number,
		.bus = bus->number,
		.devfn = devfn,
		.phase = phase,
		.error = error,
		.raw = raw,
		.detail = detail,
	};
	spinlock_lock(&pci_enum_lock);
	if (pci_enum_count < PCI_ENUM_TRACE_LIMIT)
		pci_enum_events[pci_enum_count++] = event;
	else if (pci_enum_dropped != UINT_MAX)
		pci_enum_dropped++;
	spinlock_unlock(&pci_enum_lock);
out:
	errno = saved_errno;
}

static void pci_enum_end(bool enabled)
{
	struct pci_enum_event batch[PCI_ENUM_TRACE_LIMIT];
	unsigned int first, count, filtered, dropped;
	int saved_errno = errno;

	if (!enabled)
		return;
	spinlock_lock(&pci_enum_lock);
	pci_enum_active--;
	if (pci_enum_active || pci_enum_flushing)
		goto unlock;
	pci_enum_flushing = true;
	for (;;) {
		first = pci_enum_printed;
		count = pci_enum_count;
		filtered = pci_enum_filtered;
		dropped = pci_enum_dropped;
		memcpy(batch, pci_enum_events, count * sizeof(*batch));
		pci_enum_printed = count;
		spinlock_unlock(&pci_enum_lock);
		log_debug("PCI enum trace count=%u filtered=%u dropped=%u",
			 count, filtered, dropped);
		for (unsigned int i = first; i < count; i++) {
			struct pci_enum_event *event = &batch[i];

			log_debug("PCI enum trace %04x:%02x:%02x.%u phase=%u"
				 " error=%d raw=%#x detail=%#x", event->domain,
				 event->bus, PCI_SLOT(event->devfn),
				 PCI_FUNC(event->devfn), event->phase,
				 event->error, event->raw, event->detail);
		}
		spinlock_lock(&pci_enum_lock);
		if (pci_enum_active || pci_enum_printed == pci_enum_count)
			break;
	}
	pci_enum_flushing = false;
unlock:
	spinlock_unlock(&pci_enum_lock);
	errno = saved_errno;
}

bool pci_scan_observation_complete(void)
{
	int saved_errno = errno;
	bool complete;

	spinlock_lock(&pci_enum_lock);
	complete = !pci_enum_active && !pci_enum_flushing &&
		   pci_enum_count == pci_enum_printed;
	spinlock_unlock(&pci_enum_lock);
	errno = saved_errno;
	return complete;
}

#define PCI_POST_ROOT_BUS_LIMIT 4U
#define PCI_POST_ROOT_POINTS 2U
#define PCI_POST_ROOT_WAIT_MS 1000U
#define PCI_POST_ROOT_LINK_STATUS 0x12U

struct pci_post_root_event {
	uint16_t domain;
	uint8_t bus;
	uint8_t parent_bus;
	uint8_t parent_devfn;
	unsigned int checkpoint;
	unsigned int order;
	uint64_t relative_ms;
	uint64_t completed_ms;
	uint32_t vendor;
	uint16_t link;
	int vendor_error;
	int link_error;
};

static spinlock pci_post_root_lock = spinlock_initiator;
static bool pci_post_root_claimed;

static void pci_post_root_observe(pci_host_bridge *host)
{
	struct pci_post_root_event events[PCI_POST_ROOT_BUS_LIMIT *
					 PCI_POST_ROOT_POINTS];
	struct pci_bus *buses[PCI_POST_ROOT_BUS_LIMIT];
	pci_bus *bus;
	unsigned int count = 0, recorded = 0;
	bool flushed;
	uint64_t started;
	int saved_errno = errno;
	int r;

	if (!host || !host->root_bus || !pci_enum_enabled())
		goto out;
	r = device_handoff_mutation_begin();
	if (r)
		goto out;
	if (!timer_is_initialized())
		goto end;
	spinlock_lock(&pci_enum_lock);
	flushed = !pci_enum_active && !pci_enum_flushing &&
		  pci_enum_printed == pci_enum_count;
	spinlock_unlock(&pci_enum_lock);
	if (!flushed)
		goto end;
	for (bus = host->domain.buses;
	     bus && count < PCI_POST_ROOT_BUS_LIMIT; bus = bus->next) {
		if (bus->parent && bus->self && !bus->devices)
			buses[count++] = bus;
	}
	if (!count)
		goto end;
	spinlock_lock(&pci_post_root_lock);
	if (pci_post_root_claimed) {
		spinlock_unlock(&pci_post_root_lock);
		goto end;
	}
	pci_post_root_claimed = true;
	spinlock_unlock(&pci_post_root_lock);
	started = timer_read_milliseconds();
	for (unsigned int point = 0; point < PCI_POST_ROOT_POINTS; point++) {
		if (point)
			msleep(PCI_POST_ROOT_WAIT_MS);
		for (unsigned int i = 0; i < count; i++) {
			struct pci_post_root_event *event = &events[recorded];
			pci_dev *bridge = buses[i]->self;

			*event = (struct pci_post_root_event) {
				.domain = buses[i]->domain->number,
				.bus = buses[i]->number,
				.parent_bus = bridge->bus->number,
				.parent_devfn = bridge->devfn,
				.checkpoint = point,
				.order = recorded,
				.vendor = UINT32_MAX,
				.link = UINT16_MAX,
				.link_error = ENOTSUP,
			};
			event->relative_ms = timer_read_milliseconds() - started;
			event->vendor_error =
				pci_bus_read_config(buses[i], PCI_DEVFN(0, 0),
						    PCI_VENDOR_ID, 4, &event->vendor);
			if (bridge->pcie_cap >= 0x40U &&
			    !(bridge->pcie_cap & 3U) && bridge->pcie_cap <=
			    PCI_CFG_SPACE_SIZE - PCI_POST_ROOT_LINK_STATUS - 2U)
				event->link_error =
					pci_read_config_word(bridge, bridge->pcie_cap +
							     PCI_POST_ROOT_LINK_STATUS,
							     &event->link);
			event->completed_ms = timer_read_milliseconds() - started;
			recorded++;
		}
	}
end:
	device_handoff_mutation_end();
	if (recorded) {
		log_debug("PCI post-root after-enum-flush buses=%u records=%u wait-ms=%u",
			 count, recorded, PCI_POST_ROOT_WAIT_MS);
		for (unsigned int i = 0; i < recorded; i++) {
			struct pci_post_root_event *event = &events[i];

			log_debug("PCI post-root %04x:%02x:00.0 parent=%02x:%02x.%u"
				 " point=%u order=%u at-ms=%" FMT_U64
				 " done-ms=%" FMT_U64 " vendor-ret=%d raw=%#x"
				 " link-ret=%d link=%#x", event->domain, event->bus,
				 event->parent_bus, PCI_SLOT(event->parent_devfn),
				 PCI_FUNC(event->parent_devfn), event->checkpoint,
				 event->order, event->relative_ms, event->completed_ms,
				 event->vendor_error, event->vendor,
				 event->link_error, event->link);
		}
	}
out:
	errno = saved_errno;
}

/* Explicit read-only checkpoints around the existing scan finalization. */
#define PCI_SCAN_PHASE_EVENTS 64U
#define PCI_SCAN_PHASE_CANDIDATES 4U
#define PCI_SCAN_PHASE_BRIDGES 4U

static_assert(PCI_SCAN_PHASE_CANDIDATES * 3U +
	      (PCI_SCAN_PHASE_BRIDGES * 2U + 1U) *
	      (PCI_SCAN_PHASE_BRIDGES + 1U) <= PCI_SCAN_PHASE_EVENTS,
	      "PCI scan phase read budget");

enum pci_scan_phase {
	PCI_SCAN_PHASE_FLAGS = 1,
	PCI_SCAN_PHASE_CAPABILITY,
	PCI_SCAN_PHASE_LINK,
	PCI_SCAN_PHASE_BEFORE,
	PCI_SCAN_PHASE_AFTER,
	PCI_SCAN_PHASE_ROOT,
};

struct pci_scan_phase_event {
	uint64_t at_ms, done_ms;
	uint32_t raw, bus_word;
	int result, scan_result, write_result;
	uint16_t domain, offset;
	uint8_t bus, devfn, size, phase, trigger_bus, trigger_devfn;
};

static struct {
	pci_host_bridge *host;
	pci_bus *target;
	struct pci_dev *bridges[PCI_SCAN_PHASE_BRIDGES];
	struct pci_scan_phase_event events[PCI_SCAN_PHASE_EVENTS];
	uint64_t started;
	unsigned int count, candidates, depth;
	bool stopped, overflow;
} pci_scan_phase_log;
static spinlock pci_scan_phase_lock = spinlock_initiator;
static bool pci_scan_phase_claimed;

static bool pci_scan_phase_enabled(void)
{
	const char *line;
	char option[16];
	ssize_t offset = cmdline_lookup("pci_sp");

	if (offset < 0)
		return false;
	line = cmdline_get();
	if (!line)
		return false;
	if (line[offset + sizeof("pci_sp") - 1U] != '=')
		return true;
	return cmdline_get_value(option, sizeof(option), "pci_sp") &&
		string_is_true(option);
}

static bool pci_scan_phase_quiet(pci_host_bridge *host)
{
	struct pci_dev *snapshot[64];
	device *owner = host ? host->dev : NULL;
	size_t count;
	fdt tree;

	if (!pci_host_registration_pending(host) || !owner || !owner->driver ||
	    owner->status != DEVICE_PROBING || owner->unregistering ||
	    owner->remove_pending)
		return false;
	tree = of_node_get_fdt(&owner->of);
	if (!tree || host->of_fdt != tree || host->of_node != owner->of.node ||
	    device_find_by_node(tree, owner->of.node) != owner ||
	    pci_handoff_snapshot(snapshot, ARRAY_SIZE(snapshot), &count))
		return false;
	for (size_t i = 0; i < count; i++)
		if (snapshot[i]->driver || snapshot[i]->removed ||
		    (snapshot[i]->dev && dma_device_has_mappings(snapshot[i]->dev)))
			return false;
	return true;
}

static void pci_scan_phase_begin(pci_host_bridge *host)
{
	int saved_errno = errno;
	uint64_t started;

	if (!pci_scan_phase_enabled() || !timer_is_initialized() ||
	    !pci_scan_phase_quiet(host))
		goto out;
	started = timer_read_milliseconds();
	spinlock_lock(&pci_scan_phase_lock);
	if (!pci_scan_phase_claimed) {
		pci_scan_phase_claimed = true;
		pci_scan_phase_log.host = host;
		pci_scan_phase_log.started = started;
	}
	spinlock_unlock(&pci_scan_phase_lock);
out:
	errno = saved_errno;
}

static int pci_scan_phase_read(pci_bus *bus, uint8_t devfn,
			       unsigned int offset, unsigned int size,
			       unsigned int phase, pci_dev *trigger,
			       uint32_t bus_word, int scan_result,
			       int write_result, uint32_t *value)
{
	struct pci_scan_phase_event *event;
	int saved_errno = errno, r = ENOTSUP;

	if (pci_scan_phase_log.stopped)
		goto out;
	if (pci_scan_phase_log.count >= PCI_SCAN_PHASE_EVENTS) {
		pci_scan_phase_log.overflow = true;
		pci_scan_phase_log.stopped = true;
		goto out;
	}
	if (!pci_scan_phase_quiet(pci_scan_phase_log.host)) {
		pci_scan_phase_log.stopped = true;
		goto out;
	}
	event = &pci_scan_phase_log.events[pci_scan_phase_log.count++];
	*event = (struct pci_scan_phase_event) {
		.domain = bus->domain->number, .bus = bus->number, .devfn = devfn,
		.offset = offset, .size = size, .phase = phase,
		.trigger_bus = trigger ? trigger->bus->number : UINT8_MAX,
		.trigger_devfn = trigger ? trigger->devfn : UINT8_MAX,
		.bus_word = bus_word, .scan_result = scan_result,
		.write_result = write_result,
		.at_ms = timer_read_milliseconds() - pci_scan_phase_log.started,
	};
	*value = UINT32_MAX;
	r = pci_bus_read_config(bus, devfn, offset, size, value);
	event->result = r;
	event->raw = *value;
	event->done_ms = timer_read_milliseconds() - pci_scan_phase_log.started;
out:
	errno = saved_errno;
	return r;
}

static void pci_scan_phase_point(pci_host_bridge *host, pci_bus *child,
				 pci_dev *trigger, unsigned int phase,
				 uint32_t word, int scan_result, int write_result)
{
	pci_dev *bridges[PCI_SCAN_PHASE_BRIDGES], *dev;
	pci_bus *bus;
	uint32_t value = UINT32_MAX;
	unsigned int depth = 0;
	int saved_errno = errno;

	if (!host || pci_scan_phase_log.host != host || pci_scan_phase_log.stopped)
		goto out;
	if (!pci_scan_phase_log.target) {
		dev = child ? child->self : NULL;
		if (phase != PCI_SCAN_PHASE_BEFORE || !child || child->devices ||
		    !dev || !child->parent || dev->removed ||
		    dev->pcie_cap < 0x40U || (dev->pcie_cap & 3U) ||
		    dev->pcie_cap > PCI_CFG_SPACE_SIZE - 0x12U - 2U ||
		    pci_scan_phase_log.candidates == PCI_SCAN_PHASE_CANDIDATES)
			goto out;
		for (bus = child; bus != host->root_bus; bus = bus->parent) {
			if (depth == PCI_SCAN_PHASE_BRIDGES || !bus->parent || !bus->self ||
			    bus->domain != &host->domain || bus->self->bus != bus->parent ||
			    bus->self->removed ||
			    bus->self->header_type != PCI_HEADER_TYPE_BRIDGE ||
			    (bus->self->class >> 8) != PCI_CLASS_BRIDGE_PCI)
				goto out;
			bridges[depth++] = bus->self;
		}
		pci_scan_phase_log.candidates++;
		if (pci_scan_phase_read(dev->bus, dev->devfn, dev->pcie_cap + PCI_EXP_FLAGS,
					2, PCI_SCAN_PHASE_FLAGS, trigger, word,
					scan_result, write_result, &value))
			goto out;
		value = (value & PCI_EXP_FLAGS_TYPE) >> 4;
		if (value != PCI_EXP_TYPE_ROOT_PORT && value != PCI_EXP_TYPE_DOWNSTREAM)
			goto out;
		if (pci_scan_phase_read(dev->bus, dev->devfn, dev->pcie_cap + PCI_EXP_LNKCAP,
					4, PCI_SCAN_PHASE_CAPABILITY, trigger, word,
					scan_result, write_result, &value) ||
		    !(value & PCI_EXP_LNKCAP_DLLLARC))
			goto out;
		if (pci_scan_phase_read(dev->bus, dev->devfn, dev->pcie_cap + 0x12U,
					2, PCI_SCAN_PHASE_LINK, trigger, word,
					scan_result, write_result, &value) ||
		    !(value & PCI_EXP_LNKSTA_DLLLA))
			goto out;
		pci_scan_phase_log.target = child;
		pci_scan_phase_log.depth = depth;
		memcpy(pci_scan_phase_log.bridges, bridges, depth * sizeof(*bridges));
	}
	if (phase != PCI_SCAN_PHASE_ROOT) {
		for (bus = pci_scan_phase_log.target, depth = 0;
		     bus && bus != child && depth < PCI_SCAN_PHASE_BRIDGES;
		     bus = bus->parent, depth++)
			;
		if (bus != child)
			goto out;
	}
	bus = pci_scan_phase_log.target;
	if (bus->devices || bus->domain != &host->domain || !bus->self || bus->self->removed)
		goto out;
	pci_scan_phase_read(bus, PCI_DEVFN(0, 0), PCI_VENDOR_ID, 4, phase,
			    trigger, word, scan_result, write_result, &value);
	for (unsigned int i = 0; i < pci_scan_phase_log.depth; i++) {
		dev = pci_scan_phase_log.bridges[i];
		value = UINT32_MAX;
		pci_scan_phase_read(dev->bus, dev->devfn, PCI_PRIMARY_BUS, 4, phase,
				    trigger, word, scan_result, write_result, &value);
	}
out:
	errno = saved_errno;
}

static void pci_scan_phase_finish(pci_host_bridge *host)
{
	int saved_errno = errno;

	if (!host || pci_scan_phase_log.host != host || !pci_scan_observation_complete())
		goto out;
	pci_scan_phase_log.host = NULL;
	log_debug("PCI scan-phase records=%u candidates=%u depth=%u stopped=%u overflow=%u",
		 pci_scan_phase_log.count, pci_scan_phase_log.candidates,
		 pci_scan_phase_log.depth, pci_scan_phase_log.stopped,
		 pci_scan_phase_log.overflow);
	for (unsigned int i = 0; i < pci_scan_phase_log.count; i++) {
		struct pci_scan_phase_event *event = &pci_scan_phase_log.events[i];

		log_debug("PCI scan-phase order=%u phase=%u %04x:%02x:%02x.%u offset=%#x size=%u"
			 " trigger=%02x:%02x.%u bus-word=%#x scan-ret=%d write-ret=%d"
			 " at-ms=%" FMT_U64 " done-ms=%" FMT_U64 " ret=%d raw=%#x",
			 i, event->phase, event->domain, event->bus, PCI_SLOT(event->devfn),
			 PCI_FUNC(event->devfn), event->offset, event->size,
			 event->trigger_bus, PCI_SLOT(event->trigger_devfn),
			 PCI_FUNC(event->trigger_devfn), event->bus_word,
			 event->scan_result, event->write_result, event->at_ms,
			 event->done_ms, event->result, event->raw);
	}
out:
	errno = saved_errno;
}


static pci_bus*pci_retired_hierarchies;
static spinlock pci_retired_lock=spinlock_initiator;

static bool bus_used(pci_host_bridge*host,unsigned number){
	return !!(host->bus_used[number>>3]&BIT(number&7));
}

static void mark_bus(pci_host_bridge*host,unsigned number){
	host->bus_used[number>>3]|=BIT(number&7);
}

static int next_bus_number(pci_host_bridge*host){
	unsigned n;
	for(n=host->next_bus;n<=host->bus_end;n++)if(!bus_used(host,n)){
		host->next_bus=n==255?255:n+1;
		return n;
	}
	RET(ENOSPC);
}

static pci_bus*new_bus(
	pci_host_bridge*host,pci_bus*parent,pci_dev*self,uint8_t number
){
	pci_bus*bus;
	if(unlikely(bus_used(host,number)))EPRET(EEXIST);
	if(unlikely(!(bus=zalloc(sizeof(*bus)))))EPRET(ENOMEM);
	bus->domain=&host->domain;
	bus->parent=parent,bus->self=self;
	bus->number=number,bus->primary=parent?parent->number:number;
	bus->subordinate=number;
	bus->next=host->domain.buses;
	host->domain.buses=bus;
	mark_bus(host,number);
	return bus;
}

static bool read_vendor(pci_bus*bus,uint8_t devfn,uint16_t*vendor){
	struct pci_vendor_retry retry;
	uint32_t value=0xffffffff;
	int r;
	bool rrs;

	if (pci_of_skip_config_read(bus, devfn))
		return false;
	r = pci_bus_read_config(bus, devfn, PCI_VENDOR_ID, 4, &value);
	pci_enum_record(bus, devfn, PCI_ENUM_VENDOR, r, value, 0);
	if (r)
		return false;
	r = pci_wait_reset_vendor(bus, devfn, &value, &retry);
	if (r || retry.waited_ms)
		pci_enum_record(bus, devfn, PCI_ENUM_RESET_VENDOR, r, value,
				(retry.attempts << 16) | retry.waited_ms);
	if (r)
		return false;
	rrs = (value & 0xffffU) == 1U;
	r = pci_wait_vendor_id(bus, devfn, &value, PCI_VENDOR_RETRY_MAX_MS, &retry);
	if (rrs)
		pci_enum_record(bus, devfn, PCI_ENUM_RRS_RESULT, r, value,
				(retry.attempts << 16) | retry.waited_ms);
	if (r)
		return false;
	*vendor=value&0xffff;
	return true;
}

static void add_to_bus(pci_bus*bus,pci_dev*dev){
	pci_dev**at;
	for(at=&bus->devices;*at;at=&(*at)->next);
	*at=dev;
}

static size_t pci_numa_text(pci_dev*dev,char*value,size_t size){
	int used=snprintf(
		value,size,"%d\n",
		__atomic_load_n(&dev->numa_nid,__ATOMIC_RELAXED)
	);
	return used>0&&(size_t)used<size?(size_t)used:0;
}

static int pci_numa_read(
	void*context,uint64_t offset,void*buffer,size_t size,size_t*done
){
	pci_dev*dev=context;
	char value[16];
	size_t total,count;
	if(!dev||!buffer||!done)return EINVAL;
	*done=0;
	if(!(total=pci_numa_text(dev,value,sizeof(value))))return EOVERFLOW;
	if(offset<total){
		count=MIN(size,total-(size_t)offset);
		memcpy(buffer,value+(size_t)offset,count);
		*done=count;
	}
	return 0;
}

static int pci_numa_size(void*context,size_t*size){
	pci_dev*dev=context;
	char value[16];
	if(!dev||!size)return EINVAL;
	if(!(*size=pci_numa_text(dev,value,sizeof(value))))return EOVERFLOW;
	return 0;
}

static int pci_numa_write(void*context,const void*buffer,size_t size){
	pci_dev*dev=context;
	int64_t value;
	if(!dev||!buffer||!size)return EINVAL;
	if(!ns_capable(NULL,NS_CAP_SYS_ADMIN))return EPERM;
	if(sysfs_parse_i64_base(buffer,size,0,&value))return EINVAL;
	if(value<NUMA_NO_NODE||value>=NUMA_MAX_NODES)return EINVAL;
	if(value!=NUMA_NO_NODE){
		numa_node_t node;
		if(numa_node_get((int)value,&node)||!node.online)return EINVAL;
	}
	__atomic_store_n(&dev->numa_nid,(int)value,__ATOMIC_RELEASE);
	if(dev->dev)
		__atomic_store_n(&dev->dev->numa_nid,(int)value,__ATOMIC_RELEASE);
	return 0;
}

static int pci_numa_path_append(
	char*path,size_t size,size_t*used,const char*name
){
	int written;
	if(!path||!used||!name||!name[0]||*used>=size)return EINVAL;
	written=snprintf(path+*used,size-*used,"/%s",name);
	if(written<0||(size_t)written>=size-*used)return ENAMETOOLONG;
	*used+=(size_t)written;
	return 0;
}

int pci_numa_path_format(const pci_dev*dev,char*path,size_t size){
	const pci_bus*chain[32];
	const pci_bus*bus;
	const pci_domain*domain;
	size_t depth=0,used;
	int written;
	if(!dev||!path||!size||!(bus=dev->bus)||!(domain=bus->domain)||
		!dev->name[0])return EINVAL;
	for(;bus->parent;bus=bus->parent){
		if(depth>=ARRAY_SIZE(chain)||!bus->self||bus->domain!=domain)
			return depth>=ARRAY_SIZE(chain)?ELOOP:EINVAL;
		chain[depth++]=bus;
	}
	if(bus->domain!=domain)return EINVAL;
	written=snprintf(path,size,"/devices/pci%04x:%02x",
		(unsigned)domain->number,(unsigned)bus->number);
	if(written<0||(size_t)written>=size)return ENAMETOOLONG;
	used=(size_t)written;
	while(depth){
		const pci_bus*child=chain[--depth];
		int r=pci_numa_path_append(path,size,&used,child->self->name);
		if(r)return r;
	}
	int r=pci_numa_path_append(path,size,&used,dev->name);
	if(r)return r;
	return pci_numa_path_append(path,size,&used,"numa_node");
}

static void pci_numa_sysfs_register(pci_dev*dev){
	int r;
	if(!dev||dev->numa_sysfs)return;
	if((r=pci_numa_path_format(dev,dev->numa_path,sizeof(dev->numa_path)))){
		log_warn("%s: cannot format numa_node path: %d",dev->name,r);
		return;
	}
	dev->numa_attribute.path=dev->numa_path;
	dev->numa_attribute.mode=0644;
	dev->numa_attribute.context=dev;
	dev->numa_attribute.read=pci_numa_read;
	dev->numa_attribute.get_size=pci_numa_size;
	dev->numa_attribute.write=pci_numa_write;
	r=sysfs_register_attribute(&dev->numa_attribute);
	if(r)log_warn("%s: cannot publish numa_node: %d",dev->name,r);
	else dev->numa_sysfs=true;
}

static void pci_numa_sysfs_unregister(pci_dev*dev){
	if(!dev||!dev->numa_sysfs)return;
	if(sysfs_unregister_attribute(&dev->numa_attribute)==0)
		dev->numa_sysfs=false;
	else log_warn("%s: cannot retire numa_node",dev->name);
}

static int endpoint_device_init(pci_dev*pdev){
	device*endpoint;
	device*parent;
	if(unlikely(!pdev||!pdev->bus||!pdev->bus->domain||!pdev->bus->domain->host))RET(EINVAL);
	if(unlikely(!(endpoint=zalloc(sizeof(*endpoint)))))RET(ENOMEM);
	parent=pdev->bus->domain->host->dev;
	spinlock_init(&endpoint->lock);
	spinlock_init(&endpoint->tx_lock);
	strlcpy(endpoint->id,pdev->name,sizeof(endpoint->id));
	endpoint->parent=parent;
	endpoint->status=DEVICE_STARTED;
	endpoint->data=pdev;
	endpoint->numa_nid=parent?parent->numa_nid:NUMA_NO_NODE;
	endpoint->dma_requester_id=((uint32_t)pdev->bus->number<<8)|pdev->devfn;
	endpoint->dma_requester_valid=true;
	if(parent)endpoint->of=parent->of;
	pdev->dev=endpoint;
	return 0;
}

#define PCI_LATE_BUS_LIMIT 256U

enum pci_late_status {
	PCI_LATE_ABSENT = -1,
	PCI_LATE_UNSUPPORTED = -2,
	PCI_LATE_NOT_READY = -3,
	PCI_LATE_RRS = -4,
};

struct pci_endpoint_identity {
	uint32_t id;
	uint8_t header;
};

static pci_dev *setup_function(pci_bus *bus, uint8_t devfn, uint16_t vendor,
			       const struct pci_endpoint_identity *identity, int *error)
{
	uint32_t value = UINT32_MAX;
	uint8_t raw_header = 0;
	unsigned int phase = PCI_ENUM_SETUP_ID;
	int r;
	pci_dev*dev;
	if (error)
		*error = ENOMEM;
	dev = zalloc(sizeof(*dev));
	if (unlikely(!dev)) {
		if (!identity)
			pci_enum_record(bus, devfn, PCI_ENUM_SETUP_ALLOC, ENOMEM, 0, 0);
		return NULL;
	}
	dev->bus=bus,dev->devfn=devfn,dev->vendor=vendor;
	dev->numa_nid=NUMA_NO_NODE;
	dev->irq=-1,dev->legacy_irq=-1;
	snprintf(dev->name,sizeof(dev->name),"%04x:%02x:%02x.%u",bus->domain->number,bus->number,PCI_SLOT(devfn),PCI_FUNC(devfn));
	r = pci_read_config_dword(dev, PCI_VENDOR_ID, &value);
	if (r)
		goto fail;
	if (identity && value != identity->id) {
		r = ENODEV;
		goto fail;
	}
	dev->device=value>>16;
	phase = PCI_ENUM_SETUP_CLASS;
	r = pci_read_config_dword(dev, PCI_CLASS_REVISION, &value);
	if (r)
		goto fail;
	dev->revision=value&0xff,dev->class=value>>8;
	phase = PCI_ENUM_SETUP_HEADER;
	r = pci_read_config_byte(dev, PCI_HEADER_TYPE, &dev->header_type);
	raw_header = dev->header_type;
	if (r)
		goto fail;
	if (identity && (raw_header != identity->header ||
			 (raw_header & PCI_HEADER_TYPE_MASK) != PCI_HEADER_TYPE_NORMAL)) {
		r = ENODEV;
		goto fail;
	}
	dev->header_type&=PCI_HEADER_TYPE_MASK;
	if(dev->header_type==PCI_HEADER_TYPE_NORMAL&&pci_read_config_dword(dev,0x2c,&value)==0){
		dev->subsystem_vendor=value&0xffff;
		dev->subsystem_device=value>>16;
	}
	dev->pcie_cap=pci_find_capability(dev,PCI_CAP_ID_EXP);
	dev->cfg_size=bus->domain->host->cfg_size?:
		(dev->pcie_cap?PCI_CFG_SPACE_EXP_SIZE:PCI_CFG_SPACE_SIZE);
	int rrs_error = pci_enable_rrs_sv(dev);

	if (rrs_error && !identity)
		pci_enum_record(bus, devfn, PCI_ENUM_RRS_CONFIG, rrs_error,
				dev->pcie_cap, 0);
	phase = PCI_ENUM_SETUP_BARS;
	r = pci_probe_bars(dev);
	if (r)
		goto fail;
	pci_host_bridge*host=bus->domain->host;
	dev->legacy_irq=host->ops.map_irq?host->ops.map_irq(dev):pci_of_map_irq(dev);
	dev->irq=dev->legacy_irq;
	phase = PCI_ENUM_SETUP_ENDPOINT;
	r = endpoint_device_init(dev);
	if (r)
		goto fail;
	pci_of_associate_function(dev);
	of_node function;
	bool available;
	if(pci_of_function_node(dev,&function,&available)==0){
		int nid=numa_of_node_nid(of_node_get_fdt(&function),function.node);
		if(nid>=0){
			dev->numa_nid=nid;
			if(dev->dev)dev->dev->numa_nid=nid;
		}
	}
	int acpi_nid=numa_pci_nid(
		(uint16_t)bus->domain->number,
		(uint16_t)(((uint16_t)bus->number<<8)|devfn)
	);
	if(acpi_nid>=0){
		dev->numa_nid=acpi_nid;
		if(dev->dev)dev->dev->numa_nid=acpi_nid;
	}
	if(dev->numa_nid<0&&bus->self){
		dev->numa_nid=bus->self->numa_nid;
		if(dev->dev)dev->dev->numa_nid=dev->numa_nid;
	}
	add_to_bus(bus,dev);
	pci_publish_device(dev);
	pci_numa_sysfs_register(dev);
	bus->domain->host->device_count++;
	log_info(
		"%s: [%04x:%04x] class %06x%s%s",
		dev->name,dev->vendor,dev->device,dev->class,dev->pcie_cap?" PCIe":"",dev->legacy_irq>=0?" INTx":""
	);
	if (!identity)
		pci_enum_record(bus, devfn, PCI_ENUM_SETUP_OK, 0, raw_header, dev->class);
	return dev;
	fail:
	if (!identity)
		pci_enum_record(bus, devfn, phase, r,
				phase == PCI_ENUM_SETUP_HEADER ? raw_header :
				(phase == PCI_ENUM_SETUP_BARS ||
				 phase == PCI_ENUM_SETUP_ENDPOINT ? 0 : value), raw_header);
	if (error)
		*error = r;
	/* Keep partially probed endpoints private until host cleanup. */
	if (identity && phase >= PCI_ENUM_SETUP_BARS) {
		add_to_bus(bus, dev);
		return NULL;
	}
	free(dev->dev);
	free(dev);
	return NULL;
}

static bool pci_late_host_quiet(pci_host_bridge *host)
{
	pci_bus *bus;
	unsigned int buses = 0;

	for (bus = host->domain.buses; bus; bus = bus->next) {
		unsigned int count = 0;

		if (++buses > PCI_LATE_BUS_LIMIT || bus->domain != &host->domain)
			return false;
		for (pci_dev *dev = bus->devices; dev; dev = dev->next)
			if (++count > 256U || dev->bus != bus || dev->driver || dev->removed ||
			    (dev->dev && dma_device_has_mappings(dev->dev)))
				return false;
	}
	return true;
}

static int pci_late_bus_ready(pci_host_bridge *host, pci_bus *target)
{
	pci_dev *dev = target->self;
	pci_bus *bus;
	uint32_t value;
	uint16_t flags, link;
	unsigned int depth = 0, type;
	int r;

	if (target->devices || !target->parent || !dev)
		return PCI_LATE_UNSUPPORTED;
	if (target->domain != &host->domain || target->parent->domain != &host->domain ||
	    dev->bus != target->parent || dev->removed ||
	    dev->header_type != PCI_HEADER_TYPE_BRIDGE ||
	    (dev->class >> 8) != PCI_CLASS_BRIDGE_PCI)
		return EINVAL;
	if (!dev->pcie_cap)
		return PCI_LATE_UNSUPPORTED;
	if (dev->pcie_cap < 0x40U || (dev->pcie_cap & 3U) ||
	    dev->pcie_cap > PCI_CFG_SPACE_SIZE - PCI_EXP_LNKSTA - 2U)
		return EINVAL;
	r = pci_read_config_word(dev, dev->pcie_cap + PCI_EXP_FLAGS, &flags);
	if (r)
		return r < 0 ? -r : r;
	type = (flags & PCI_EXP_FLAGS_TYPE) >> 4;
	if (type != PCI_EXP_TYPE_ROOT_PORT && type != PCI_EXP_TYPE_DOWNSTREAM)
		return PCI_LATE_UNSUPPORTED;
	r = pci_read_config_dword(dev, dev->pcie_cap + PCI_EXP_LNKCAP, &value);
	if (r)
		return r < 0 ? -r : r;
	if (!(value & PCI_EXP_LNKCAP_DLLLARC))
		return PCI_LATE_UNSUPPORTED;
	r = pci_read_config_word(dev, dev->pcie_cap + PCI_EXP_LNKSTA, &link);
	if (r)
		return r < 0 ? -r : r;
	if (!(link & PCI_EXP_LNKSTA_DLLLA))
		return PCI_LATE_NOT_READY;
	for (bus = target; bus != host->root_bus; bus = bus->parent) {
		if (++depth >= PCI_LATE_BUS_LIMIT || !bus->parent || !bus->self ||
		    bus->domain != &host->domain || bus->self->bus != bus->parent ||
		    bus->self->removed || bus->self->header_type != PCI_HEADER_TYPE_BRIDGE ||
		    (bus->self->class >> 8) != PCI_CLASS_BRIDGE_PCI ||
		    bus->number <= bus->parent->number || bus->parent->number < host->bus_start ||
		    bus->number > host->bus_end)
			return EINVAL;
		r = pci_read_config_dword(bus->self, PCI_PRIMARY_BUS, &value);
		if (r)
			return r < 0 ? -r : r;
		if ((value & 0xffU) != bus->parent->number ||
		    ((value >> 8) & 0xffU) != bus->number ||
		    ((value >> 16) & 0xffU) < target->number ||
		    ((value >> 16) & 0xffU) > host->bus_end)
			return PCI_LATE_NOT_READY;
	}
	return 0;
}

static int pci_late_read_identity(pci_bus *bus, uint8_t devfn,
				  struct pci_endpoint_identity *identity)
{
	uint32_t value = UINT32_MAX;
	int r = pci_bus_read_config(bus, devfn, PCI_VENDOR_ID, 4, &value);
	unsigned int vendor = value & 0xffffU;

	if (r)
		return r < 0 ? -r : r;
	if (!vendor || vendor == 0xffffU)
		return PCI_LATE_ABSENT;
	if (vendor == 1U)
		return PCI_LATE_RRS;
	identity->id = value;
	r = pci_bus_read_config(bus, devfn, PCI_HEADER_TYPE, 1, &value);
	if (r)
		return r < 0 ? -r : r;
	identity->header = value;
	return (value & PCI_HEADER_TYPE_MASK) == PCI_HEADER_TYPE_NORMAL ? 0 :
		PCI_LATE_UNSUPPORTED;
}

static int pci_scan_late_endpoints_impl(pci_host_bridge *host)
{
	pci_bus *bus;
	unsigned int count = 0;
	int r;

	if (!host->root_bus || host->root_bus->domain != &host->domain ||
	    host->root_bus->parent || host->root_bus->number != host->bus_start ||
	    host->domain.host != host || !pci_late_host_quiet(host))
		return EBUSY;
	for (bus = host->domain.buses; bus; bus = bus->next) {
		struct pci_endpoint_identity identity;
		uint8_t functions;

		if (++count > PCI_LATE_BUS_LIMIT)
			return ELOOP;
		r = pci_late_bus_ready(host, bus);
		if (r < 0)
			continue;
		if (r)
			return r;
		r = pci_late_read_identity(bus, 0, &identity);
		if (r < 0)
			continue;
		if (r)
			return r;
		functions = identity.header & PCI_HEADER_TYPE_MULTI ? 8 : 1;
		if (!setup_function(bus, 0, identity.id & 0xffffU, &identity, &r))
			return r < 0 ? -r : r;
		for (unsigned int fn = 1; fn < functions; fn++) {
			uint8_t devfn = PCI_DEVFN(0, fn);

			r = pci_late_read_identity(bus, devfn, &identity);
			if (r < 0)
				continue;
			if (r)
				return r;
			if (!setup_function(bus, devfn, identity.id & 0xffffU, &identity, &r))
				return r < 0 ? -r : r;
		}
	}
	return 0;
}

int pci_scan_late_endpoints(pci_host_bridge *host)
{
	int saved_errno = errno;
	int r = pci_pwrctrl_check_ready(host);

	if (r) {
		errno = saved_errno;
		return r;
	}
	r = pci_host_begin_endpoint_scan(host);

	if (!r) {
		r = device_handoff_mutation_begin();
		if (!r) {
			r = pci_scan_late_endpoints_impl(host);
			device_handoff_mutation_end();
		}
		pci_host_end_endpoint_scan(host);
	} else if (r == EALREADY) {
		r = 0;
	}
	errno = saved_errno;
	return r;
}

static int scan_bus(pci_bus*bus,uint8_t*highest);

static int scan_bridge(pci_dev*dev,uint8_t*highest){
	uint32_t value = UINT32_MAX;
	int written;
	int number,r;
	uint8_t secondary;
	pci_host_bridge*host=dev->bus->domain->host;
	r = pci_read_config_dword(dev, PCI_PRIMARY_BUS, &value);
	pci_enum_record(dev->bus, dev->devfn, PCI_ENUM_BRIDGE_BUS, r, value, 0);
	if (r)
		RET(EIO);
	secondary=(value>>8)&0xff;
	if(host->preserve_config){
		unsigned subordinate=(value>>16)&0xff;
		if(secondary<=dev->bus->number||secondary>host->bus_end||
			subordinate<secondary||subordinate>host->bus_end||bus_used(host,secondary))return EINVAL;
		pci_bus*child=new_bus(host,dev->bus,dev,secondary);
		if(!child)return ENOMEM;
		if(secondary>*highest)*highest=secondary;
		r=scan_bus(child,highest);
		child->subordinate=subordinate;
		return *highest>subordinate?EINVAL:r;
	}
	if(secondary<=dev->bus->number||secondary>host->bus_end||bus_used(host,secondary)){
		if((number=next_bus_number(host))<0)return errno?:ENOSPC;
		secondary=number;
	}
	value=(value&0xff000000)|dev->bus->number|(secondary<<8)|(0xff<<16);
	r = pci_write_config_dword(dev, PCI_PRIMARY_BUS, value);
	if (r) {
		pci_enum_record(dev->bus, dev->devfn, PCI_ENUM_BRIDGE_WRITE,
				r, value, 0);
		RET(r);
	}
	pci_bus*child=new_bus(host,dev->bus,dev,secondary);
	if (unlikely(!child)) {
		pci_enum_record(dev->bus, dev->devfn, PCI_ENUM_BRIDGE_ALLOC,
				errno ?: ENOMEM, value, 0);
		return errno ?: ENOMEM;
	}
	if(secondary>*highest)*highest=secondary;
	r = host->scan_after_reset ? pci_bridge_wait_ready(dev) : 0;
	if (r) {
		pci_enum_record(dev->bus, dev->devfn, PCI_ENUM_BRIDGE_READY,
				r, secondary, 0);
		r = 0;
	} else {
		r = scan_bus(child, highest);
	}
	child->subordinate=*highest;
	value=(value&0xff00ffff)|((uint32_t)*highest<<16);
	pci_scan_phase_point(host, child, dev, PCI_SCAN_PHASE_BEFORE,
			     value, r, ENOTSUP);
	written = pci_write_config_dword(dev, PCI_PRIMARY_BUS, value);
	pci_scan_phase_point(host, child, dev, PCI_SCAN_PHASE_AFTER,
			     value, r, written);

	pci_enum_record(dev->bus, dev->devfn, PCI_ENUM_BRIDGE_SCAN,
			r, value, written);
	return r;
}

static int scan_slot(pci_bus*bus,unsigned slot,uint8_t*highest){
	uint8_t header=0;
	uint16_t vendor;
	pci_dev*dev;
	uint8_t devfn=PCI_DEVFN(slot,0);
	if(!read_vendor(bus,devfn,&vendor))return 0;
	dev = setup_function(bus, devfn, vendor, NULL, NULL);
	if (!dev)
		RET(ENOMEM);
	if((dev->class>>8)==PCI_CLASS_BRIDGE_PCI&&dev->header_type==PCI_HEADER_TYPE_BRIDGE)
		scan_bridge(dev,highest);
	int header_result = pci_read_config_byte(dev, PCI_HEADER_TYPE, &header);

	pci_enum_record(bus, devfn, PCI_ENUM_SLOT_HEADER, header_result, header, 0);
	if (header_result || !(header & PCI_HEADER_TYPE_MULTI))
		return 0;
	for(unsigned fn=1;fn<8;fn++){
		devfn=PCI_DEVFN(slot,fn);
		if(!read_vendor(bus,devfn,&vendor))continue;
		dev = setup_function(bus, devfn, vendor, NULL, NULL);
		if (!dev)
			RET(ENOMEM);
		if((dev->class>>8)==PCI_CLASS_BRIDGE_PCI&&dev->header_type==PCI_HEADER_TYPE_BRIDGE){
			int r=scan_bridge(dev,highest);
			if(r)return r;
		}
	}
	return 0;
}

static int scan_bus(pci_bus*bus,uint8_t*highest){
	int r,ret=0;
	unsigned slots=32;
	uint16_t flags;
	pci_dev*bridge=bus->self;
	if(bridge&&bridge->pcie_cap&&
		!pci_read_config_word(bridge,bridge->pcie_cap+PCI_EXP_FLAGS,&flags)){
		unsigned type=(flags&PCI_EXP_FLAGS_TYPE)>>4;
		if(type==PCI_EXP_TYPE_ROOT_PORT||type==PCI_EXP_TYPE_DOWNSTREAM)slots=1;
	}
	for(unsigned slot=0;slot<slots;slot++)
		if((r=scan_slot(bus,slot,highest))!=0&&!ret)ret=r;
	if(*highest>bus->subordinate)bus->subordinate=*highest;
	return ret;
}

static int pci_scan_cleanup_impl(pci_host_bridge*host){
	pci_bus*bus,*root;
	int r,rollback=0;
	if(unlikely(!host))return EINVAL;
	root=host->root_bus;
	if(host->domain.buses&&!root)return EFAULT;
	/* Do not partially dismantle a hierarchy.  Every bound endpoint must first
	* prove that remove cannot leave live DMA behind. */
	for(bus=host->domain.buses;bus;bus=bus->next)
		for(pci_dev*dev=bus->devices;dev;dev=dev->next)
			if((r=pci_quiesce_bound_device(dev))!=0)return r;
	for(bus=host->domain.buses;bus;bus=bus->next)
		for(pci_dev*dev=bus->devices;dev;dev=dev->next){
			if(dev->dev&&dma_device_has_mappings(dev->dev))return EBUSY;
		}
	for(bus=host->domain.buses;bus;bus=bus->next)
		for(pci_dev*dev=bus->devices;dev;dev=dev->next){
			dev->cleanup_iommu_attached=dev->dev&&
				iommu_device_is_attached(dev->dev);
		}
	/* Detach every endpoint before the first successful remove callback.  A
	* refusal therefore leaves all driver bindings and endpoint allocations
	* available for a later retry. */
	for(bus=host->domain.buses;bus;bus=bus->next)
		for(pci_dev*dev=bus->devices;dev;dev=dev->next)
			if(dev->cleanup_iommu_attached&&(r=iommu_detach_device(dev->dev))!=0)goto reattach;
	for(bus=host->domain.buses;bus;bus=bus->next)
		for(pci_dev*dev=bus->devices;dev;dev=dev->next)
			dev->cleanup_iommu_attached=false;
	for(bus=host->domain.buses;bus;bus=bus->next){
		pci_dev*dev;
		for(dev=bus->devices;dev;dev=dev->next){
			pci_release_bound_device(dev);
			pci_free_irq_vectors(dev);
			pci_clear_master(dev);
			pci_disable_device(dev);
			dev->removed=true;
			dev->driver_data=NULL;
			dev->irq=dev->legacy_irq=-1;
			memzero(dev->resource,sizeof(dev->resource));
			pci_numa_sysfs_unregister(dev);
			pci_unpublish_device(dev);
			if(dev->dev){
				dev->dev->parent=NULL;
				dev->dev->status=DEVICE_STOPPED;
			}
		}
	}
	/* pci_get_device() exposes uncounted pointers. Keep a disconnected
	* hierarchy as a tombstone so an in-flight reader cannot observe freed or
	* subsequently reused host-controller memory. */
	if(root){
		root->retired_domain.number=host->domain.number;
		root->retired_domain.buses=host->domain.buses;
		for(bus=root->retired_domain.buses;bus;bus=bus->next)
			bus->domain=&root->retired_domain;
		spinlock_lock(&pci_retired_lock);
		root->retired_next=pci_retired_hierarchies;
		pci_retired_hierarchies=root;
		spinlock_unlock(&pci_retired_lock);
	}
	host->domain.buses=NULL,host->root_bus=NULL,host->device_count=0;
	memzero(host->bus_used,sizeof(host->bus_used));
	return 0;
	reattach:
	for(bus=host->domain.buses;bus;bus=bus->next)
		for(pci_dev*dev=bus->devices;dev;dev=dev->next){
			int restore;
			if(dev->cleanup_iommu_attached&&dev->dev&&!iommu_device_is_attached(dev->dev)&&(restore=pci_iommu_attach_device(dev))!=0){
				if(!rollback)rollback=restore;
				log_error("%s: failed to restore endpoint IOMMU attachment: %s",dev->name,strerror(restore));
			}
			dev->cleanup_iommu_attached=false;
		}
	return rollback?:r;
}

int pci_scan_cleanup(pci_host_bridge*host){
	int error = pci_host_scan_enter(host);

	if (error)
		return error;
	error = device_handoff_mutation_begin();
	if (!error) {
		error = pci_scan_cleanup_impl(host);
		device_handoff_mutation_end();
	}
	pci_host_scan_exit(host);
	return error;
}

static int pci_scan_host_impl(pci_host_bridge*host){
	uint8_t highest;
	int r;
	if(unlikely(!host))RET(EINVAL);
	if((r=pci_scan_cleanup(host))!=0)return r;
	host->next_bus=host->bus_start==255?255:host->bus_start+1;
	host->root_bus=new_bus(host,NULL,NULL,host->bus_start);
	if(unlikely(!host->root_bus))return errno?:ENOMEM;
	highest=host->bus_start;
	return scan_bus(host->root_bus,&highest);
}

int pci_scan_host(pci_host_bridge*host){
	int error = pci_host_scan_enter(host);
	bool observed;

	if (error)
		return error;
	error = pci_pwrctrl_check_ready(host);
	if (error) {
		pci_host_scan_exit(host);
		return error;
	}
	error = device_handoff_mutation_begin();
	if (error) {
		pci_host_scan_exit(host);
		return error;
	}
	pci_scan_phase_begin(host);
	observed = pci_enum_begin();
	error=pci_scan_host_impl(host);
	if (host)
		host->scan_after_reset = false;
	if (host && host->root_bus)
		pci_enum_record(host->root_bus, 0, PCI_ENUM_ROOT_DONE,
				error, host->device_count, 0);
	pci_scan_phase_point(host, NULL, NULL, PCI_SCAN_PHASE_ROOT,
			     0, error, ENOTSUP);
	device_handoff_mutation_end();
	pci_enum_end(observed);
	if (!error)
		pci_post_root_observe(host);
	pci_scan_phase_finish(host);
	pci_host_scan_exit(host);
	return error;
}
