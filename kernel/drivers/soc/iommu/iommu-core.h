/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_IOMMU_IOMMU_CORE_H
#define KERNEL_DRIVERS_SOC_IOMMU_IOMMU_CORE_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/iommu.h>
#include<kernel/pci/pci.h>

typedef struct iommu_attachment iommu_attachment;
typedef struct iommu_iova_reservation{
	uint64_t start,end;
	bool pending;
	iommu_attachment*owner;
	struct iommu_iova_reservation*next;
	struct iommu_iova_reservation*global_next;
}iommu_iova_reservation;

typedef struct iommu_iova_claim{
	iommu_domain*domain;
	uint64_t start,end;
	struct iommu_iova_claim*next;
}iommu_iova_claim;

struct iommu_attachment{
	device*consumer;
	iommu_provider*provider;
	iommu_domain*domain;
	iommu_fwspec*specs;
	iommu_iova_reservation*reserved;
	/* The consumer's own iommu-addresses ranges, parsed once at attach. */
	uint64_t(*dt_reserved)[2];
	size_t dt_reserved_count;
	int dt_reserved_error;
	unsigned spec_count;
	unsigned active;
	bool detaching;
	bool rollback_failed;
	iommu_attachment*next;
};

extern int iommu_attachment_snapshot_get(device*consumer,iommu_attachment***out,size_t*out_count);
extern void iommu_attachment_snapshot_put(iommu_attachment**items,size_t count);
extern int iommu_parse_pci_map(
	fdt tree,int node,uint32_t requester_id,int*provider_node,iommu_fwspec*spec
);
extern int iommu_find_iova_domain(
	iommu_domain*domain,uint64_t minimum,uint64_t limit,size_t size,uint64_t*iova
);
extern int iommu_attachment_reserve_iova(iommu_attachment*attachment,uint64_t start,uint64_t end);
/* Drops the reservation exactly [start,end] that attachment made; ENOENT if none. */
extern int iommu_attachment_unreserve_iova(iommu_attachment*attachment,uint64_t start,uint64_t end);
extern int iommu_mapping_claim(iommu_domain*domain,device*consumer,uint64_t start,size_t size,
	bool allow_owner,iommu_iova_claim*claim);
extern void iommu_mapping_release(iommu_iova_claim*claim);

#endif
