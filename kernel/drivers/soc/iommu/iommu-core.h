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

struct iommu_attachment{
	device*consumer;
	iommu_provider*provider;
	iommu_domain*domain;
	iommu_fwspec*specs;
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
extern int iommu_reserved_iova_next(iommu_domain*domain,uint64_t start,size_t size,uint64_t*next);

#endif
