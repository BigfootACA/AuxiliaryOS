/*
 * Shared ARM LPAE stage-1 page-table helpers for the SMMUv1/v2/v3 drivers.
 * This header is private to kernel/drivers/soc/iommu.
 */

#ifndef _DRIVERS_IOMMU_ARM_SMMU_PGTABLE_H
#define _DRIVERS_IOMMU_ARM_SMMU_PGTABLE_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<kernel/core/spinlock.h>
#include<kernel/soc/dma.h>
#include<kernel/task/wait-event.h>

#define ARM_LPAE_PAGE_SHIFT 12U
#define ARM_LPAE_PAGE_SIZE  BIT(ARM_LPAE_PAGE_SHIFT)
#define ARM_LPAE_ENTRIES    512U
#define ARM_LPAE_ADDR_MASK  0x0000fffffffff000ULL
#define ARM_LPAE_VALID      BIT(0)
#define ARM_LPAE_TABLE      BIT(1)
#define ARM_LPAE_AF         BIT(10)
#define ARM_LPAE_NG         BIT(11)
#define ARM_LPAE_SH_ISH     (3ULL<<8)
#define ARM_LPAE_SH_OSH     (2ULL<<8)
#define ARM_LPAE_AP_UNPRIV  BIT(6)
#define ARM_LPAE_AP_RO      BIT(7)
#define ARM_LPAE_ATTR_DEVICE    (0ULL<<2)
#define ARM_LPAE_ATTR_NORMAL    (1ULL<<2)
#define ARM_LPAE_ATTR_NC        (2ULL<<2)
#define ARM_LPAE_ATTR_SYS_CACHE (3ULL<<2)
/* Index 3 (0xf4): Inner Non-Cacheable, Outer Write-Back RWA (system cache / LLCC). */
#define ARM_LPAE_MAIR           0x00000000f444ff04ULL
#define ARM_LPAE_MAIR_ARM32  UINT64_C(0xf404ff44)
#define ARM_LPAE_PXN        BIT(53)
#define ARM_LPAE_UXN        BIT(54)

typedef struct arm_lpae_page arm_lpae_page;
typedef struct arm_lpae_pgtable arm_lpae_pgtable;
typedef enum arm_lpae_format{
	ARM_LPAE_FORMAT_AARCH64_S1,
	ARM_LPAE_FORMAT_ARM_32_LPAE_S1,
}arm_lpae_format;

struct arm_lpae_page{
	uint64_t*entries;
	dma_addr_t dma;
	arm_lpae_page*next;
	bool cpu_coherent;
};

struct arm_lpae_pgtable{
	device*dev;
	arm_lpae_page*pages;
	arm_lpae_page*root;
	arm_lpae_page*last_leaf;
	uint64_t last_base;
	uint64_t pa_mask;
	uint8_t iova_bits;
	uint8_t start_level;
	uint32_t lifecycle;
	arm_lpae_format format;
	spinlock lock;
	wait_queue idle;
};

extern int arm_lpae_pgtable_init(arm_lpae_pgtable *table,device *dev,unsigned iova_bits,uint64_t pa_mask);
extern int arm_lpae_pgtable_init_format(
	arm_lpae_pgtable*table,device*dev,unsigned iova_bits,uint64_t pa_mask,
	arm_lpae_format format
);
extern void arm_lpae_pgtable_destroy(arm_lpae_pgtable *table);
extern int arm_lpae_map(arm_lpae_pgtable *table,uint64_t iova,uint64_t paddr,size_t size,unsigned prot);
extern int arm_lpae_remap(
	arm_lpae_pgtable*table,uint64_t iova,uint64_t paddr,size_t size,
	unsigned old_prot,unsigned new_prot
);
/* The returned prefix ends before an absent mapping or a partial block. */
extern size_t arm_lpae_unmap(arm_lpae_pgtable *table,uint64_t iova,size_t size);
extern uint64_t arm_lpae_iova_to_phys(arm_lpae_pgtable *table,uint64_t iova);
/*
 * 0 when every page of [iova, iova + size) translates to paddr at the same
 * offset with exactly the entry a map with prot writes; ENOENT when a page
 * is unmapped, EEXIST when one translates elsewhere or with other attributes;
 * EINVAL or ERANGE for arguments arm_lpae_map would refuse.
 */
extern int arm_lpae_mapping_matches(arm_lpae_pgtable *table,uint64_t iova,uint64_t paddr,size_t size,unsigned prot);
extern size_t arm_lpae_unmapped_span(arm_lpae_pgtable *table,uint64_t iova,size_t max_size);

#endif
