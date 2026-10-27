/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * PCI BAR probing, assignment and enable helpers
 */

#define TAG "pci-resource"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include <kernel/soc/dma.h>
#include<kernel/pci/pci.h>
#include"pci-internal.h"

static unsigned int bar_count(const pci_dev *dev)
{
	if (dev->header_type == PCI_HEADER_TYPE_NORMAL)
		return PCI_NUM_BARS;
	if (dev->header_type == PCI_HEADER_TYPE_BRIDGE)
		return 2;
	return 0;
}

static int probe_one_bar(pci_dev *dev, unsigned int bar, unsigned int count,
			 unsigned int *consumed)
{
	uint32_t orig,mask,orig_hi=0,mask_hi=0,attr;
	uint64_t base,size,bits;
	unsigned where=PCI_BASE_ADDRESS_0+bar*4;
	struct pci_resource*res=&dev->resource[bar];
	int r;
	*consumed=1;
	CHKRET(pci_read_config_dword(dev,where,&orig));
	CHKRET(pci_write_config_dword(dev,where,0xffffffff));
	if((r=pci_read_config_dword(dev,where,&mask))!=0){
		pci_write_config_dword(dev,where,orig);
		return r;
	}
	CHKRET(pci_write_config_dword(dev,where,orig));
	if(mask==0||mask==0xffffffff)return 0;
	attr=orig?orig:mask;
	if(attr&1){
		uint32_t m=mask&~3U;
		if(!m)return 0;
		size=(uint32_t)(~m)+1U;
		base=orig&~3U;
		res->flags=PCI_RESOURCE_IO;
	}else{
		bool is64=((attr>>1)&3)==2;
		if(is64){
			if (bar + 1 >= count)
				return 0;
			CHKRET(pci_read_config_dword(dev,where+4,&orig_hi));
			CHKRET(pci_write_config_dword(dev,where+4,0xffffffff));
			if((r=pci_read_config_dword(dev,where+4,&mask_hi))!=0){
				pci_write_config_dword(dev,where+4,orig_hi);
				return r;
			}
			CHKRET(pci_write_config_dword(dev,where+4,orig_hi));
			*consumed=2;
			bits=((uint64_t)mask_hi<<32)|(mask&~0xfU);
			if(!bits)return 0;
			size=~bits+1;
			base=((uint64_t)orig_hi<<32)|(orig&~0xfU);
		}else{
			uint32_t m=mask&~0xfU;
			if(!m)return 0;
			size=(uint32_t)(~m)+1U;
			base=orig&~0xfU;
			if(base>UINT32_MAX-size+1)base=0;
		}
		res->flags=PCI_RESOURCE_MEM;
		if(attr&BIT(3))res->flags|=PCI_RESOURCE_PREFETCH;
		if(is64)res->flags|=PCI_RESOURCE_MEM64;
	}
	if(!size||(size&(size-1)))return 0;
	res->bus_addr=base,res->size=size,res->assigned=base!=0;
	return 0;
}

static void probe_rom(pci_dev*dev,unsigned where){
	uint32_t orig=0,mask=0,m;
	struct pci_resource*res=&dev->resource[PCI_ROM_RESOURCE];
	if(pci_read_config_dword(dev,where,&orig)!=0)return;
	if(pci_write_config_dword(dev,where,0xfffffffe)!=0)return;
	if(pci_read_config_dword(dev,where,&mask)!=0)return;
	pci_write_config_dword(dev,where,orig);
	m=mask&~0x7ffU;
	if(!m||m==0xfffff800)return;
	res->size=(uint32_t)(~m)+1U;
	res->bus_addr=orig&~0x7ffU;
	res->flags=PCI_RESOURCE_MEM|PCI_RESOURCE_ROM;
	res->assigned=res->bus_addr!=0;
}

int pci_probe_bars(pci_dev*dev){
	uint16_t command;
	unsigned count,i,used;
	if(unlikely(!dev))RET(EINVAL);
	count = bar_count(dev);
	if (!count)
		return 0;
	CHKRET(pci_read_config_word(dev,PCI_COMMAND,&command));
	pci_write_config_word(dev,PCI_COMMAND,command&~(PCI_COMMAND_IO|PCI_COMMAND_MEMORY));
	for(i=0;i<count;i+=used){
		int r;
		used=1;
		r = probe_one_bar(dev, i, count, &used);
		if (r) {
			pci_write_config_word(dev,PCI_COMMAND,command);
			return r;
		}
	}
	probe_rom(dev,dev->header_type==PCI_HEADER_TYPE_BRIDGE?0x38:0x30);
	pci_write_config_word(dev,PCI_COMMAND,command);
	return 0;
}

struct resource_span {
	uint64_t start, end;
	bool valid;
};

static int resource_limit(pci_dev *dev, const struct pci_resource *res, uint64_t *limit)
{
	pci_bus *bus;
	unsigned int depth = 0;
	uint32_t value;
	int r;

	*limit = (res->flags & PCI_RESOURCE_MEM64) &&
		 !(res->flags & (PCI_RESOURCE_IO | PCI_RESOURCE_ROM)) ? UINT64_MAX : UINT32_MAX;
	for (bus = dev->bus; bus && bus->parent; bus = bus->parent) {
		if (++depth >= 256 || !bus->self || bus->self->bus != bus->parent ||
		    bus->self->header_type != PCI_HEADER_TYPE_BRIDGE)
			return EINVAL;
		if (!(res->flags & PCI_RESOURCE_PREFETCH)) {
			*limit = UINT32_MAX;
			break;
		}
		if (!(res->flags & PCI_RESOURCE_MEM64))
			break;
		r = pci_read_config_dword(bus->self, 0x24, &value);
		if (r)
			return r < 0 ? -r : r;
		if ((value & 0x000f000fU) != 0x00010001U) {
			*limit = UINT32_MAX;
			break;
		}
	}
	return 0;
}

static bool window_type(const struct pci_window *w, const struct pci_resource *res,
			bool fallback)
{
	if (!!(w->flags & PCI_RESOURCE_IO) != !!(res->flags & PCI_RESOURCE_IO))
		return false;
	if (res->flags & PCI_RESOURCE_IO)
		return !fallback;
	if (!(w->flags & PCI_RESOURCE_MEM))
		return false;
	if (fallback)
		return (res->flags & PCI_RESOURCE_PREFETCH) && !(w->flags & PCI_RESOURCE_PREFETCH);
	return !!(w->flags & PCI_RESOURCE_PREFETCH) == !!(res->flags & PCI_RESOURCE_PREFETCH);
}

static bool window_fits(const struct pci_window *w, const struct pci_resource *res,
			uint64_t base, uint64_t limit)
{
	return w->size && w->size - 1 <= UINT64_MAX - w->bus_start &&
	       res->size && res->size <= w->size && base >= w->bus_start &&
	       base - w->bus_start <= w->size - res->size &&
	       base <= limit && res->size - 1 <= limit - base;
}

static bool under_bus(pci_bus *bus, pci_bus *parent)
{
	for (unsigned int depth = 0; bus && depth < 256; depth++, bus = bus->parent)
		if (bus == parent)
			return true;
	return false;
}

static bool window_cpu_fits(const struct pci_window *w, const struct pci_resource *res,
			    uint64_t base)
{
	uint64_t offset = base - w->bus_start;

	return offset <= UINT64_MAX - w->cpu_start && w->cpu_start + offset <= UINTN_MAX &&
	       res->size <= SIZE_MAX && res->size - 1 <= UINTN_MAX - (w->cpu_start + offset);
}

static unsigned int resource_kind(const struct pci_resource *res)
{
	return res->flags & PCI_RESOURCE_IO ? 0 : res->flags & PCI_RESOURCE_PREFETCH ? 2 : 1;
}

static void span_add(struct resource_span *span, uint64_t base, uint64_t size)
{
	if (!span->valid) {
		span->start = base;
		span->end = base + size - 1;
		span->valid = true;
	} else {
		span->start = MIN(span->start, base);
		span->end = MAX(span->end, base + size - 1);
	}
}

static bool intersects(uint64_t base, uint64_t size, uint64_t start, uint64_t end)
{
	return base <= end && start <= base + size - 1;
}

static bool bars_conflict(pci_host_bridge *host, struct pci_resource *self,
			  uint64_t base, uint64_t *end)
{
	pci_bus *bus;
	bool conflict = false;

	*end = 0;
	for (bus = host->domain.buses; bus; bus = bus->next)
		for (pci_dev *dev = bus->devices; dev; dev = dev->next)
			for (unsigned int i = 0; i < PCI_NUM_RESOURCES; i++) {
				struct pci_resource *res = &dev->resource[i];

				if (res == self || !res->assigned || !res->size ||
				    !!(res->flags & PCI_RESOURCE_IO) !=
				    !!(self->flags & PCI_RESOURCE_IO))
					continue;
				if (intersects(base, self->size, res->bus_addr,
					       res->bus_addr + res->size - 1)) {
					*end = MAX(*end, res->bus_addr + res->size - 1);
					conflict = true;
				}
			}
	return conflict;
}

static bool placement_conflict(pci_host_bridge *host, pci_dev *owner,
			       struct pci_resource *self, uint64_t base, uint64_t *end)
{
	pci_bus *bus;
	bool conflict = false;

	if (bars_conflict(host, self, base, end))
		return true;
	for (pci_bus *branch = host->domain.buses; branch; branch = branch->next) {
		struct resource_span spans[3] = {0};
		bool inside = under_bus(owner->bus, branch);

		if (!branch->parent || !branch->self)
			continue;
		for (bus = host->domain.buses; bus; bus = bus->next) {
			if (!under_bus(bus, branch))
				continue;
			for (pci_dev *dev = bus->devices; dev; dev = dev->next)
				for (unsigned int i = 0; i < PCI_NUM_RESOURCES; i++) {
					struct pci_resource *res = &dev->resource[i];

					if (res != self && res->assigned && res->size)
						span_add(&spans[resource_kind(res)],
								 res->bus_addr, res->size);
				}
		}
		if (inside)
			span_add(&spans[resource_kind(self)], base, self->size);
		for (unsigned int kind = 0; kind < ARRAY_SIZE(spans); kind++) {
			struct resource_span *span = &spans[kind];
			uint64_t mask = kind ? 0xfffffU : 0xfffU;

			if (!span->valid || (kind == 0) != !!(self->flags & PCI_RESOURCE_IO) ||
			    (inside && kind != resource_kind(self)))
				continue;
			span->start &= ~mask;
			span->end |= mask;
			if (!inside) {
				if (intersects(base, self->size, span->start, span->end)) {
					*end = MAX(*end, span->end);
					conflict = true;
				}
				continue;
			}
			for (bus = host->domain.buses; bus; bus = bus->next) {
				if (under_bus(bus, branch))
					continue;
				for (pci_dev *dev = bus->devices; dev; dev = dev->next)
					for (unsigned int i = 0; i < PCI_NUM_RESOURCES; i++) {
						struct pci_resource *res = &dev->resource[i];

						if (res == self || !res->assigned || !res->size ||
						    !!(res->flags & PCI_RESOURCE_IO) != (kind == 0))
							continue;
						if (intersects(res->bus_addr, res->size,
							       span->start, span->end)) {
							*end = MAX(*end,
								   (res->bus_addr + res->size - 1) | mask);
							conflict = true;
						}
					}
			}
		}
	}
	return conflict;
}

static struct pci_window *firmware_window(pci_host_bridge *host,
					  struct pci_resource *res, uint64_t limit)
{
	for (unsigned int fallback = 0; fallback < 2; fallback++)
		for (unsigned int i = 0; i < host->window_count; i++)
			if (window_type(&host->windows[i], res, fallback) &&
			    window_fits(&host->windows[i], res, res->bus_addr, limit))
				return &host->windows[i];
	return NULL;
}

static bool resource_valid(pci_dev *dev, unsigned int bar)
{
	struct pci_resource *res = &dev->resource[bar];
	unsigned int count = bar_count(dev);
	unsigned int flags = res->flags;

	if (!count || (res->size & (res->size - 1)))
		return false;
	if (bar == PCI_ROM_RESOURCE)
		return flags == (PCI_RESOURCE_MEM | PCI_RESOURCE_ROM);
	if (bar >= count || (flags & PCI_RESOURCE_ROM))
		return false;
	if (flags & PCI_RESOURCE_IO)
		return flags == PCI_RESOURCE_IO;
	if (!(flags & PCI_RESOURCE_MEM) ||
	    (flags & ~(PCI_RESOURCE_MEM | PCI_RESOURCE_MEM64 | PCI_RESOURCE_PREFETCH)))
		return false;
	if ((flags & PCI_RESOURCE_MEM64) &&
	    (bar + 1 >= count || dev->resource[bar + 1].size))
		return false;
	return true;
}

static int prepare_resources(pci_host_bridge *host)
{
	pci_bus *bus;
	uint64_t limit, end;
	int r;

	for (bus = host->domain.buses; bus; bus = bus->next)
		for (pci_dev *dev = bus->devices; dev; dev = dev->next)
			for (unsigned int i = 0; i < PCI_NUM_RESOURCES; i++) {
				struct pci_resource *res = &dev->resource[i];

				if (!res->size)
					continue;
				if (!resource_valid(dev, i))
					return EINVAL;
				r = resource_limit(dev, res, &limit);
				if (r)
					return r;
				if (res->assigned && !(res->bus_addr & (res->size - 1)) &&
				    firmware_window(host, res, limit))
					continue;
				if (dev->driver || res->virt ||
				    (dev->dev && dma_device_has_mappings(dev->dev)))
					return EBUSY;
				res->assigned = false;
				res->cpu_addr = 0;
			}
	for (bus = host->domain.buses; bus; bus = bus->next)
		for (pci_dev *dev = bus->devices; dev; dev = dev->next)
			for (unsigned int i = 0; i < PCI_NUM_RESOURCES; i++) {
				struct pci_resource *res = &dev->resource[i];

				if (!res->assigned || !res->size ||
				    !bars_conflict(host, res, res->bus_addr, &end))
					continue;
				if (dev->driver || res->virt ||
				    (dev->dev && dma_device_has_mappings(dev->dev)))
					return EBUSY;
				res->assigned = false;
				res->cpu_addr = 0;
			}
	for (bus = host->domain.buses; bus; bus = bus->next)
		for (pci_dev *dev = bus->devices; dev; dev = dev->next) {
			uint16_t command, disabled = 0, check;

			for (unsigned int i = 0; i < PCI_NUM_RESOURCES; i++)
				if (dev->resource[i].size && !dev->resource[i].assigned)
					disabled |= dev->resource[i].flags & PCI_RESOURCE_IO ?
						PCI_COMMAND_IO : PCI_COMMAND_MEMORY;
			if (!disabled)
				continue;
			r = pci_read_config_word(dev, PCI_COMMAND, &command);
			if (r)
				return r < 0 ? -r : r;
			if (!(command & disabled))
				continue;
			r = pci_write_config_word(dev, PCI_COMMAND, command & ~disabled);
			if (r)
				return r < 0 ? -r : r;
			r = pci_read_config_word(dev, PCI_COMMAND, &check);
			if (r || check != (command & ~disabled))
				return r ? (r < 0 ? -r : r) : EIO;
		}
	/* New placements stay undecoded until pci_enable_device() checks every BAR. */
	return 0;
}

static int map_resource(struct pci_resource *res, struct pci_window *w)
{
	memory_map_flags flags = {.num = MEM_FLAG_RW};
	uint64_t offset = res->bus_addr - w->bus_start, cpu;
	int saved_errno = errno, error;
	void *virt;

	if (offset > UINT64_MAX - w->cpu_start)
		return EOVERFLOW;
	cpu = w->cpu_start + offset;
	if (cpu > UINTN_MAX || res->size > SIZE_MAX || res->size - 1 > UINTN_MAX - cpu)
		return EOVERFLOW;
	errno = 0;
	virt = (void *)mm_map_kernel_phy_mem((uintn_t)cpu, (size_t)res->size, MEM_MMIO, flags);
	error = errno;
	errno = saved_errno;
	if (!virt)
		return error ? (error < 0 ? -error : error) : ENOMEM;
	res->cpu_addr = cpu;
	res->virt = virt;
	return 0;
}

static int place_bar(pci_dev *dev, unsigned int bar, uint64_t base, struct pci_window *w)
{
	struct pci_resource *res = &dev->resource[bar], next = *res;
	uint32_t old[2], value, low, high = base >> 32;
	bool wide = (res->flags & PCI_RESOURCE_MEM64) && bar != PCI_ROM_RESOURCE;
	unsigned int where = bar == PCI_ROM_RESOURCE ?
		(dev->header_type == PCI_HEADER_TYPE_BRIDGE ? 0x38 : 0x30) :
		PCI_BASE_ADDRESS_0 + bar * 4;
	int r, restore = 0, rc;

	r = pci_read_config_dword(dev, where, &old[0]);
	if (r)
		return r < 0 ? -r : r;
	if (wide) {
		r = pci_read_config_dword(dev, where + 4, &old[1]);
		if (r)
			return r < 0 ? -r : r;
	}
	low = (uint32_t)base | (old[0] & (bar == PCI_ROM_RESOURCE ? 0x7ffU :
		(res->flags & PCI_RESOURCE_IO ? 3U : 15U)));
	r = pci_write_config_dword(dev, where, low);
	if (!r && wide)
		r = pci_write_config_dword(dev, where + 4, high);
	if (!r) {
		r = pci_read_config_dword(dev, where, &value);
		if (!r && value != low)
			r = EIO;
	}
	if (!r && wide) {
		r = pci_read_config_dword(dev, where + 4, &value);
		if (!r && value != high)
			r = EIO;
	}
	if (!r) {
		next.bus_addr = base;
		next.assigned = true;
		r = map_resource(&next, w);
		if (!r) {
			*res = next;
			w->next = base > UINT64_MAX - res->size ? UINT64_MAX :
				MAX(w->next, base + res->size);
			return 0;
		}
	}
	for (unsigned int i = 0; i < (wide ? 2U : 1U); i++) {
		rc = pci_write_config_dword(dev, where + i * 4, old[i]);
		if (rc && !restore)
			restore = rc;
	}
	for (unsigned int i = 0; i < (wide ? 2U : 1U); i++) {
		rc = pci_read_config_dword(dev, where + i * 4, &value);
		if ((rc || value != old[i]) && !restore)
			restore = rc ? rc : EIO;
	}
	r = restore ? restore : r;
	return r < 0 ? -r : r;
}

static int assign_one(pci_host_bridge *host, pci_dev *dev, unsigned int bar)
{
	struct pci_resource *res = &dev->resource[bar];
	uint64_t candidate, end, limit, next;
	struct pci_window *w;
	int r;

	if (!res->size || res->virt)
		return 0;
	r = resource_limit(dev, res, &limit);
	if (r)
		return r;
	if (res->assigned) {
		w = firmware_window(host, res, limit);
		return w ? map_resource(res, w) : ENOSPC;
	}
	for (unsigned int fallback = 0; fallback < 2; fallback++)
		for (unsigned int i = 0; i < host->window_count; i++) {
			w = &host->windows[i];
			if (!window_type(w, res, fallback) ||
			    w->bus_start > UINT64_MAX - (res->size - 1))
				continue;
			candidate = round_up(w->bus_start, res->size);
			while (window_fits(w, res, candidate, limit)) {
				if (!window_cpu_fits(w, res, candidate))
					break;
				if (!placement_conflict(host, dev, res, candidate, &end))
					return place_bar(dev, bar, candidate, w);
				if (end == UINT64_MAX || end + 1 > UINT64_MAX - (res->size - 1))
					break;
				next = round_up(end + 1, res->size);
				if (next <= candidate)
					break;
				candidate = next;
			}
		}
	return ENOSPC;
}


int pci_assign_resources(pci_host_bridge*host){
	pci_bus*bus;
	pci_dev*dev;
	int r,ret=0;
	if(unlikely(!host))RET(EINVAL);
	if (host->window_count > PCI_MAX_WINDOWS)
		return EINVAL;
	if(host->preserve_config){
		if(!host->ops.map_resource)return ENOTSUP;
		for(bus=host->domain.buses;bus;bus=bus->next)
			for(dev=bus->devices;dev;dev=dev->next)
				for(unsigned i=0;i<PCI_NUM_RESOURCES;i++){
					struct pci_resource*res=&dev->resource[i];
					uint64_t end;
					if(!res->size)continue;
					r=!res->assigned||res->bus_addr&(res->size-1)||
						res->size-1>UINT64_MAX-res->bus_addr?EINVAL:0;
					if(!r&&bars_conflict(host,res,res->bus_addr,&end))r=EBUSY;
					if(!r)r=host->ops.map_resource(host,res);
					if(r){res->assigned=false;if(!ret)ret=r;}
				}
		return ret;
	}
	r = prepare_resources(host);
	if (r)
		return r;
	for(unsigned i=0;i<host->window_count;i++)
		host->windows[i].next=host->windows[i].bus_start;
	for(bus=host->domain.buses;bus;bus=bus->next)
		for(dev=bus->devices;dev;dev=dev->next)
			for(unsigned i=0;i<PCI_NUM_RESOURCES;i++)if(
				(r=assign_one(host,dev,i))!=0
				){
					if(!ret)ret=r;
					log_warn(
						"%s BAR%u (%llu bytes) unassigned: %s",
						dev->name,i,(unsigned long long)dev->resource[i].size,strerror(r)
					);
			}
	return ret;
}

static int pci_enable_upstream(pci_dev *dev)
{
	pci_dev *bridge = dev->bus ? dev->bus->self : NULL;
	uint16_t command;

	if (!bridge)
		return 0;
	CHKRET(pci_enable_device(bridge));
	CHKRET(pci_read_config_word(bridge, PCI_COMMAND, &command));
	if (command & PCI_COMMAND_MASTER)
		return 0;
	CHKRET(pci_write_config_word(bridge,PCI_COMMAND,command|PCI_COMMAND_MASTER));
	CHKRET(pci_read_config_word(bridge, PCI_COMMAND, &command));
	return command & PCI_COMMAND_MASTER ? 0 : EIO;
}

static int command_update_checked(pci_dev *dev, uint16_t clear, uint16_t set)
{
	uint16_t command, desired, check;
	int r;

	r = pci_read_config_word(dev, PCI_COMMAND, &command);
	if (r)
		return r;
	desired = (command & ~clear) | set;
	if (desired == command)
		return 0;
	r = pci_write_config_word(dev, PCI_COMMAND, desired);
	if (r)
		return r;
	r = pci_read_config_word(dev, PCI_COMMAND, &check);
	if (r)
		return r;
	return check == desired ? 0 : EIO;
}

int pci_enable_device(pci_dev*dev){
	uint16_t enable = 0;
	if(unlikely(!dev))RET(EINVAL);
	if(unlikely(dev->removed))RET(ENODEV);
	for(unsigned i=0;i<PCI_NUM_RESOURCES;i++){
		struct pci_resource*r=&dev->resource[i];
		if(r->size&&!r->assigned)RET(ENOSPC);
		if (r->size && !r->virt)
			RET(ENOMEM);
		if(!r->size)continue;
		enable|=(r->flags&PCI_RESOURCE_IO)?PCI_COMMAND_IO:PCI_COMMAND_MEMORY;
	}
	CHKRET(pci_enable_upstream(dev));
	return command_update_checked(dev, 0, enable);
}

int pci_disable_device_checked(pci_dev *dev)
{
	return command_update_checked(dev, PCI_COMMAND_IO | PCI_COMMAND_MEMORY, 0);
}

int pci_set_master_checked(pci_dev *dev)
{
	return command_update_checked(dev, 0, PCI_COMMAND_MASTER);
}

int pci_clear_master_checked(pci_dev *dev)
{
	return command_update_checked(dev, PCI_COMMAND_MASTER, 0);
}

void pci_disable_device(pci_dev *dev)
{
	(void)pci_disable_device_checked(dev);
}

void pci_set_master(pci_dev *dev)
{
	(void)pci_set_master_checked(dev);
}

void pci_clear_master(pci_dev *dev)
{
	(void)pci_clear_master_checked(dev);
}
void*pci_iomap(pci_dev*dev,unsigned bar){
	if(!dev||dev->removed||bar>=PCI_NUM_RESOURCES)return NULL;
	return dev->resource[bar].virt;
}
uint64_t pci_resource_start(const pci_dev*dev,unsigned bar){
	return dev&&!dev->removed&&bar<PCI_NUM_RESOURCES?
		dev->resource[bar].cpu_addr:0;
}
uint64_t pci_resource_len(const pci_dev*dev,unsigned bar){
	return dev&&!dev->removed&&bar<PCI_NUM_RESOURCES?
		dev->resource[bar].size:0;
}
