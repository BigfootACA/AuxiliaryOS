/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_BASE_DMA_PRIVATE_H
#define KERNEL_DRIVERS_BASE_DMA_PRIVATE_H

#include <defines.h>
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/mm/cache.h>
#include <kernel/core/kernel.h>
#include <kernel/mm/memory.h>
#include <kernel/core/fdt.h>
#include <kernel/mm/fault.h>
#include <kernel/core/of.h>
#include <kernel/core/driver.h>
#include <kernel/soc/dma.h>
#include <kernel/soc/iommu.h>
#include <platform.h>

extern spinlock dma_devices_lock;
extern dma_device*dma_devices;

typedef struct dma_iommu_batch dma_iommu_batch;
extern int dma_iommu_map_range(device*dev,uint64_t paddr,size_t size,uint64_t limit,
	size_t alignment,const char*caller,dma_addr_t*dma);
#ifdef CONFIG_SELFTEST
/* Entries looked at to find, add and remove DMA addresses. */
extern unsigned long dma_iommu_test_steps;
#define dma_count_step() ((void)dma_iommu_test_steps++)
extern void dma_iommu_test_fail_batch_alloc(device*dev);
extern int dma_iommu_map_test_range(device*dev,uint64_t paddr,size_t size,
	uint64_t limit,size_t alignment,const char*caller,dma_addr_t*dma);
extern int dma_iommu_test_map_translated(
	device*dev,uint64_t paddr,size_t size,dma_addr_t*dma
);
extern int dma_iommu_test_reserved_map(device*dev,uint64_t iova,bool batch);
#ifdef CONFIG_FULL_SELFTEST
/* physical is UINT64_MAX for a buffer whose physical address is not asked about. */
extern unsigned int dma_coherent_test_compare(device*dev,void*cpu,uint64_t physical,
	dma_addr_t dma,size_t size,dma_direction direction);
#endif
#else
#define dma_count_step() ((void)0)
#endif
/* What an unmap did with an address. RETAINED: the device may still reach it. */
typedef enum dma_unmap_state{
	DMA_UNMAP_NONE,
	DMA_UNMAP_DONE,
	DMA_UNMAP_RETAINED,
}dma_unmap_state;
typedef struct dma_bounce dma_bounce;
extern dma_unmap_state dma_iommu_unmap_range(device*dev,uint64_t iova,size_t size);
extern int iommu_reserved_iova_overlap(const iommu_domain*domain,uint64_t start,size_t size,
	uint64_t*reserved_start,uint64_t*reserved_end,char*owner_id,size_t owner_size);
extern bool iommu_reserved_iova_warn_once(device*consumer);
extern int dma_iommu_reserve(device*dev,uint64_t limit,size_t size,
	uint64_t alignment,uint64_t offset,uint64_t required,
	dma_iommu_batch**out,uint64_t*address);
extern void dma_iommu_unreserve(dma_iommu_batch*batch);
/* Select explicit or coherent-fallback IOVA alignment and offset. */
extern void dma_noncontiguous_reserve_policy(size_t required,uint64_t physical_color,
	bool preserve_order,uint64_t*alignment,uint64_t*offset);
/* A bounce page passed in is taken over, and *bounce cleared, when the map fails. */
extern dma_addr_t dma_stream_map(device*dev,void*cpu,uint64_t physical,
	size_t size,dma_direction direction,dma_bounce**bounce);
/* The bounce page is taken over unless the address is not a streaming one. */
extern dma_unmap_state dma_stream_unmap(device*dev,dma_addr_t address,size_t size,
	dma_direction direction,dma_bounce*bounce);
#ifdef CONFIG_SELFTEST
/* For one device: cache syncs of retiring mappings, and bounce pages given back. */
extern device*dma_test_watched;
extern unsigned int dma_stream_test_syncs,dma_bounce_test_freed;
#endif
extern bool dma_stream_sync(device*dev,dma_addr_t address,size_t size,
	dma_direction direction,bool for_cpu);
extern bool dma_stream_has_mappings(device*dev);
extern int dma_stream_shutdown(device*dev);
extern int dma_stream_check_coverage(bool(*covered)(device*,void*),void*context);
/* A small buffer whose pages are apart, mapped by way of a page of its own. */
extern bool dma_bounce_needed(const void*cpu,size_t size);
extern dma_bounce*dma_bounce_new(device*dev,void*cpu,size_t size,uint64_t mask);
extern void*dma_bounce_copy(dma_bounce*bounce);
extern void dma_bounce_free(dma_bounce*bounce);
extern void dma_bounce_add(dma_bounce*bounce,dma_addr_t address);
extern dma_bounce*dma_bounce_take(device*dev,dma_addr_t address);
extern void dma_bounce_copy_back(dma_bounce*bounce,dma_direction direction);
extern void dma_bounce_finish(dma_bounce*bounce,dma_direction direction);
extern void dma_bounce_sync(device*dev,dma_addr_t address,size_t size,dma_direction direction,bool for_cpu);
extern void dma_for_device(device*dev,void*cpu,size_t size,dma_direction dir);
extern void dma_for_cpu(device*dev,void*cpu,size_t size,dma_direction dir);
typedef enum dma_iommu_test_event{
	DMA_IOMMU_TEST_DOMAIN_PINNED,
	DMA_IOMMU_TEST_RESERVATION_UNLINKED,
	DMA_IOMMU_TEST_MAP_STARTED,
	DMA_IOMMU_TEST_ALIAS_CLAIMED,
}dma_iommu_test_event;
typedef void(*dma_iommu_test_hook)(device*dev,dma_iommu_test_event event,void*data);
extern void dma_iommu_test_set_hook(dma_iommu_test_hook hook,void*data);

#endif
