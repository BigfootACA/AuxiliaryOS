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
#include<kernel/pci/pci.h>
#include"pci-internal.h"
#include<kernel/core/device-handoff.h>
#include <kernel/core/boot-trace.h>
#include <kernel/core/kernel.h>
#include <kernel/time/timer.h>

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
		log_info("PCI enum trace count=%u filtered=%u dropped=%u",
			 count, filtered, dropped);
		for (unsigned int i = first; i < count; i++) {
			struct pci_enum_event *event = &batch[i];

			log_info("PCI enum trace %04x:%02x:%02x.%u phase=%u"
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
		log_info("PCI post-root after-enum-flush buses=%u records=%u wait-ms=%u",
			 count, recorded, PCI_POST_ROOT_WAIT_MS);
		for (unsigned int i = 0; i < recorded; i++) {
			struct pci_post_root_event *event = &events[i];

			log_info("PCI post-root %04x:%02x:00.0 parent=%02x:%02x.%u"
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
	int r = pci_bus_read_config(bus, devfn, PCI_VENDOR_ID, 4, &value);
	bool rrs;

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
	endpoint->dma_requester_id=((uint32_t)pdev->bus->number<<8)|pdev->devfn;
	endpoint->dma_requester_valid=true;
	if(parent)endpoint->of=parent->of;
	pdev->dev=endpoint;
	return 0;
}

static pci_dev*setup_function(pci_bus*bus,uint8_t devfn,uint16_t vendor){
	uint32_t value = UINT32_MAX;
	uint8_t raw_header = 0;
	unsigned int phase = PCI_ENUM_SETUP_ID;
	int r;
	pci_dev*dev;
	dev = zalloc(sizeof(*dev));
	if (unlikely(!dev)) {
		pci_enum_record(bus, devfn, PCI_ENUM_SETUP_ALLOC, ENOMEM, 0, 0);
		return NULL;
	}
	dev->bus=bus,dev->devfn=devfn,dev->vendor=vendor;
	dev->irq=-1,dev->legacy_irq=-1;
	snprintf(dev->name,sizeof(dev->name),"%04x:%02x:%02x.%u",bus->domain->number,bus->number,PCI_SLOT(devfn),PCI_FUNC(devfn));
	r = pci_read_config_dword(dev, PCI_VENDOR_ID, &value);
	if (r)
		goto fail;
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
	dev->header_type&=PCI_HEADER_TYPE_MASK;
	if(dev->header_type==PCI_HEADER_TYPE_NORMAL&&pci_read_config_dword(dev,0x2c,&value)==0){
		dev->subsystem_vendor=value&0xffff;
		dev->subsystem_device=value>>16;
	}
	dev->pcie_cap=pci_find_capability(dev,PCI_CAP_ID_EXP);
	dev->cfg_size=bus->domain->host->cfg_size?:
		(dev->pcie_cap?PCI_CFG_SPACE_EXP_SIZE:PCI_CFG_SPACE_SIZE);
	int rrs_error = pci_enable_rrs_sv(dev);

	if (rrs_error)
		pci_enum_record(bus, devfn, PCI_ENUM_RRS_CONFIG, rrs_error,
				dev->pcie_cap, 0);
	phase = PCI_ENUM_SETUP_BARS;
	r = pci_probe_bars(dev);
	if (r)
		goto fail;
	dev->legacy_irq=pci_of_map_irq(dev);
	dev->irq=dev->legacy_irq;
	phase = PCI_ENUM_SETUP_ENDPOINT;
	r = endpoint_device_init(dev);
	if (r)
		goto fail;
	add_to_bus(bus,dev);
	pci_publish_device(dev);
	bus->domain->host->device_count++;
	log_info(
		"%s: [%04x:%04x] class %06x%s%s",
		dev->name,dev->vendor,dev->device,dev->class,dev->pcie_cap?" PCIe":"",dev->legacy_irq>=0?" INTx":""
	);
	pci_enum_record(bus, devfn, PCI_ENUM_SETUP_OK, 0, raw_header, dev->class);
	return dev;
	fail:
	pci_enum_record(bus, devfn, phase, r,
			phase == PCI_ENUM_SETUP_HEADER ? raw_header :
			(phase == PCI_ENUM_SETUP_BARS ||
			 phase == PCI_ENUM_SETUP_ENDPOINT ? 0 : value), raw_header);
	free(dev->dev);
	free(dev);
	return NULL;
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
	written = pci_write_config_dword(dev, PCI_PRIMARY_BUS, value);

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
	if(!(dev=setup_function(bus,devfn,vendor)))RET(ENOMEM);
	if((dev->class>>8)==PCI_CLASS_BRIDGE_PCI&&dev->header_type==PCI_HEADER_TYPE_BRIDGE)
		scan_bridge(dev,highest);
	int header_result = pci_read_config_byte(dev, PCI_HEADER_TYPE, &header);

	pci_enum_record(bus, devfn, PCI_ENUM_SLOT_HEADER, header_result, header, 0);
	if (header_result || !(header & PCI_HEADER_TYPE_MULTI))
		return 0;
	for(unsigned fn=1;fn<8;fn++){
		devfn=PCI_DEVFN(slot,fn);
		if(!read_vendor(bus,devfn,&vendor))continue;
		if(!(dev=setup_function(bus,devfn,vendor)))RET(ENOMEM);
		if((dev->class>>8)==PCI_CLASS_BRIDGE_PCI&&dev->header_type==PCI_HEADER_TYPE_BRIDGE){
			int r=scan_bridge(dev,highest);
			if(r)return r;
		}
	}
	return 0;
}

static int scan_bus(pci_bus*bus,uint8_t*highest){
	int r,ret=0;
	for(unsigned slot=0;slot<32;slot++)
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
			if(dev->cleanup_iommu_attached&&dev->dev&&!iommu_device_is_attached(dev->dev)&&(restore=iommu_attach_device(dev->dev))!=0){
				if(!rollback)rollback=restore;
				log_error("%s: failed to restore endpoint IOMMU attachment: %s",dev->name,strerror(restore));
			}
			dev->cleanup_iommu_attached=false;
		}
	return rollback?:r;
}

int pci_scan_cleanup(pci_host_bridge*host){
	int error=device_handoff_mutation_begin();
	if(error)return error;
	error=pci_scan_cleanup_impl(host);
	device_handoff_mutation_end();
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
	int error=device_handoff_mutation_begin();
	bool observed;

	if(error)return error;
	observed = pci_enum_begin();
	error=pci_scan_host_impl(host);
	if (host)
		host->scan_after_reset = false;
	if (host && host->root_bus)
		pci_enum_record(host->root_bus, 0, PCI_ENUM_ROOT_DONE,
				error, host->device_count, 0);
	device_handoff_mutation_end();
	pci_enum_end(observed);
	if (!error)
		pci_post_root_observe(host);
	return error;
}
