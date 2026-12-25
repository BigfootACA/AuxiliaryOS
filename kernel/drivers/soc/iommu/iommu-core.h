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
typedef struct iommu_group iommu_group;

struct iommu_domain_pin{
	iommu_attachment*attachment;
};

typedef struct iommu_map_owner{
	iommu_attachment*attachment;
	unsigned refs,direct;
	struct iommu_map_owner*next;
}iommu_map_owner;

typedef struct iommu_direct_page{
	uint64_t iova,physical;
	unsigned refs;
	iommu_map_owner*owners;
	struct iommu_direct_page*next;
}iommu_direct_page;

typedef struct iommu_direct_ref{
	iommu_direct_page*page;
	uint64_t iova;
	struct iommu_direct_ref*next;
}iommu_direct_ref;

struct iommu_group{
	iommu_domain*domain;
	mutex ownership_lock;
	/* The mapped pages by IOVA: pages[], then a larger table as they grow in number. */
	iommu_direct_page*pages[512],**table;
	size_t table_size,page_count;
	uint64_t retiring_iova;
	size_t retiring_size;
	size_t retiring_done,retiring_run;
	iommu_attachment*retiring_attachment;
	bool retiring_direct;
	mutex mapping_lock;
	unsigned refs,allocations;
	iommu_group*next;
};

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
	iommu_group*group;
	iommu_fwspec*specs;
	iommu_iova_reservation*reserved;
	iommu_direct_ref*direct;
	/* The consumer's own iommu-addresses ranges, parsed once at attach. */
	uint64_t(*dt_reserved)[2];
	size_t dt_reserved_count;
	int dt_reserved_error;
	unsigned spec_count;
	unsigned active;
	bool detaching;
	bool rollback_failed;
	bool streams_detached;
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
extern int iommu_find_iova_domain_aligned(
	iommu_domain*domain,uint64_t minimum,uint64_t limit,size_t size,uint64_t align,uint64_t*iova
);
extern int iommu_attachment_reserve_iova(iommu_attachment*attachment,uint64_t start,uint64_t end);
/* Drops the reservation exactly [start,end] that attachment made; ENOENT if none. */
extern int iommu_attachment_unreserve_iova(iommu_attachment*attachment,uint64_t start,uint64_t end);
extern int iommu_reserved_iova_overlap(const iommu_domain*domain,uint64_t start,size_t size,
	uint64_t*reserved_start,uint64_t*reserved_end,char*owner_id,size_t owner_size);
extern bool iommu_reserved_iova_warn_once(device*consumer);
extern int iommu_mapping_claim(iommu_domain*domain,device*consumer,uint64_t start,size_t size,
	bool allow_owner,iommu_iova_claim*claim);
extern void iommu_mapping_release(iommu_iova_claim*claim);
extern int iommu_mapping_guard_lock_attachment(iommu_attachment*attachment);
extern void iommu_mapping_guard_unlock_attachment(iommu_attachment*attachment);
extern int iommu_owned_map(iommu_attachment*attachment,uint64_t iova,uint64_t physical,
	size_t size,unsigned prot);
extern size_t iommu_owned_unmap(iommu_attachment*attachment,uint64_t iova,size_t size,bool foreign);
extern int iommu_owned_get(iommu_attachment*attachment,uint64_t iova,uint64_t physical);
extern int iommu_owned_release_all(iommu_attachment*attachment);
extern int iommu_owned_direct_get(iommu_attachment*attachment,uint64_t iova,uint64_t physical);
extern int iommu_owned_direct_get_range(iommu_attachment*attachment,uint64_t iova,uint64_t physical,
	size_t size);
extern int iommu_owned_direct_put(iommu_attachment*attachment);
extern bool iommu_owned_empty(iommu_group*group);

#ifdef CONFIG_SELFTEST
typedef enum iommu_ownership_test_event{
	IOMMU_OWNERSHIP_TEST_MAP_MAPPED,
}iommu_ownership_test_event;
typedef void(*iommu_ownership_test_hook)(iommu_ownership_test_event event,void*data);
extern void iommu_ownership_test_set_hook(iommu_ownership_test_hook hook,void*data);
/* The most pages one lookup may have to pass. */
extern size_t iommu_owned_test_longest(iommu_group*group);
#endif

#endif
