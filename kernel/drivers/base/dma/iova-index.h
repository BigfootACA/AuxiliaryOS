/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_BASE_DMA_IOVA_INDEX_H
#define KERNEL_DRIVERS_BASE_DMA_IOVA_INDEX_H

#include "dma-private.h"
#include <avltree.h>

typedef struct dma_iommu_page dma_iommu_page;
typedef struct dma_iommu_mapping dma_iommu_mapping;

/*
 * IOMMU translations are shared by all consumers in one identity-mapped
 * domain.  Keep a separate per-device owner record for accounting while these
 * reference-counted records prevent aliases from remapping one another's PTEs.
 */
struct dma_iommu_mapping {
	const iommu_domain *domain;
	uint64_t iova;
	uint64_t paddr;
	unsigned int prot;
	unsigned int refs;
	bool changing;
};

/*
 * One page that a device has mapped, or one whole reserved range.  Within a
 * domain, entries either cover the same page or do not overlap.
 */
struct dma_iommu_page {
	avl_node by_iova, by_device;
	device *dev;
	const iommu_domain *domain;
	dma_iommu_mapping *mapping;
	uint64_t iova;
	uint64_t paddr;
	size_t size;
	/* Free space below this entry, and the most below any entry of its subtree. */
	uint64_t hole, largest_hole;
	unsigned int prot;
	unsigned int refs;
	/* Provider callbacks run outside dma_iommu_lock.  A transitional entry
	 * reserves this IOVA so another mapper cannot install it concurrently. */
	bool changing;
	bool reserved;
	dma_iommu_batch *batch;
};

/* All of these run under dma_iommu_lock and never allocate. */
extern void dma_iova_link(dma_iommu_page *page);
extern void dma_iova_unlink(dma_iommu_page *page);
/* The first entry of the domain that ends after iova, and the one after an entry. */
extern dma_iommu_page *dma_iova_first(const iommu_domain *domain, uint64_t iova);
extern dma_iommu_page *dma_iova_next(dma_iommu_page *page);
extern dma_iommu_page *dma_iova_overlap(const iommu_domain *domain, uint64_t iova, size_t size);
/* The first address from iova on with size bytes free, or ENOSPC. */
extern int dma_iova_find_free(const iommu_domain *domain, uint64_t iova, size_t size,
			      uint64_t *found);
extern dma_iommu_page *dma_iova_device_overlap(device *dev, uint64_t iova, size_t size);
/* The first entry of the lowest device at or above dev. */
extern dma_iommu_page *dma_iova_device_first(device *dev);

#endif
