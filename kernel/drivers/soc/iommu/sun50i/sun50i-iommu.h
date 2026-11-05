/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_IOMMU_SUN50I_IOMMU_H
#define KERNEL_DRIVERS_SOC_IOMMU_SUN50I_IOMMU_H

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <list.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>
#include <kernel/mm/mmio.h>
#include <kernel/core/irq.h>
#include <kernel/core/log.h>
#include <kernel/core/spinlock.h>
#include <kernel/task/task.h>
#include <kernel/task/sync.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/soc/dma.h>
#include <kernel/soc/iommu.h>
#include <kernel/soc/reset.h>
#include <kernel/soc/clock.h>
#include <platform.h>

#define SUN50I_RESET_REG                 0x010U
#define SUN50I_ENABLE_REG                0x020U
#define SUN50I_BYPASS_REG                0x030U
#define SUN50I_AUTO_GATING_REG           0x040U
#define SUN50I_TTB_REG                   0x050U
#define SUN50I_TLB_PREFETCH_REG          0x070U
#define SUN50I_TLB_FLUSH_REG             0x080U
#define SUN50I_INT_ENABLE_REG            0x100U
#define SUN50I_INT_CLEAR_REG             0x104U
#define SUN50I_INT_STATUS_REG            0x108U
#define SUN50I_INT_ERR_ADDR_REG(n)       (0x110U+(n)*4U)
#define SUN50I_INT_ERR_ADDR_L1_REG       0x130U
#define SUN50I_INT_ERR_ADDR_L2_REG       0x134U
#define SUN50I_INT_ERR_DATA_REG(n)       (0x150U+(n)*4U)
#define SUN50I_L1PG_INT_REG              0x180U
#define SUN50I_L2PG_INT_REG              0x184U
#define SUN50I_DM_AUT_CTRL_REG(d)        (0x0b0U+((d)/2U)*4U)
#define SUN50I_DM_RD_UNAVAILABLE(d,m)    BIT((((d)&1U)*16U)+((m)*2U))
#define SUN50I_DM_WR_UNAVAILABLE(d,m)    BIT((((d)&1U)*16U)+((m)*2U)+1U)

#define SUN50I_RESET_RELEASE_ALL         UINT32_MAX
#define SUN50I_ENABLE                    BIT(0)
#define SUN50I_AUTO_GATING_ENABLE        BIT(0)
#define SUN50I_TLB_PREFETCH_ALL          0x3fU
#define SUN50I_TLB_FLUSH_PTW             BIT(17)
#define SUN50I_TLB_FLUSH_MACRO           BIT(16)
#define SUN50I_TLB_FLUSH_MICRO_ALL       0x3fU
#define SUN50I_INT_INVALID_L2            BIT(17)
#define SUN50I_INT_INVALID_L1            BIT(16)
#define SUN50I_INT_MASTER_MASK           0x3fU
#define SUN50I_INT_MASK \
	(SUN50I_INT_INVALID_L1|SUN50I_INT_INVALID_L2|SUN50I_INT_MASTER_MASK)

#define SUN50I_DT_ENTRIES                4096U
#define SUN50I_PT_ENTRIES                256U
#define SUN50I_DT_SIZE                   (SUN50I_DT_ENTRIES*sizeof(uint32_t))
#define SUN50I_DT_ALLOC_SIZE             (SUN50I_DT_SIZE*2U)
#define SUN50I_PT_SIZE                   (SUN50I_PT_ENTRIES*sizeof(uint32_t))
#define SUN50I_DTE_VALID                 1U
#define SUN50I_PTE_VALID                 BIT(1)
#define SUN50I_DTE_ADDRESS_MASK          0xfffffc00U
#define SUN50I_PTE_ADDRESS_MASK          0xfffff000U
#define SUN50I_PTE_ACI_SHIFT             4U
#define SUN50I_PTE_ACI_MASK              (0xfU<<SUN50I_PTE_ACI_SHIFT)
#define SUN50I_MASTER_COUNT              6U
#define SUN50I_POLL_SPINS                2000000U

enum sun50i_aci {
	SUN50I_ACI_UNUSED = 0,
	SUN50I_ACI_NONE,
	SUN50I_ACI_READ,
	SUN50I_ACI_WRITE,
	SUN50I_ACI_READ_WRITE,
};

typedef struct sun50i_iommu_hw sun50i_iommu_hw;
typedef struct sun50i_iommu_domain sun50i_iommu_domain;

struct sun50i_iommu_domain {
	iommu_domain core;
	sun50i_iommu_hw *hw;
	uint32_t *directory;
	dma_addr_t directory_dma;
	void *directory_allocation;
	dma_addr_t directory_allocation_dma;
	uint32_t **page_tables;
	dma_addr_t *page_table_dma;
	spinlock lock;
	unsigned allocation_refs;
	unsigned attach_refs;
};

struct sun50i_iommu_hw {
	device *dev;
	uint8_t *base;
	size_t length;
	unsigned irq;
	clk *clock;
	reset_control *reset;
	iommu_provider provider;
	sun50i_iommu_domain *shared_domain;
	mutex lifecycle_lock;
	spinlock register_lock;
	bool irq_registered;
	bool clock_enabled;
	bool reset_deasserted;
	bool enabled;
};

extern uint32_t sun50i_read(sun50i_iommu_hw *hw, unsigned reg);
extern void sun50i_write(sun50i_iommu_hw *hw, unsigned reg, uint32_t value);
extern void sun50i_disable(sun50i_iommu_hw *hw);
extern iommu_domain *sun50i_domain_alloc(iommu_provider *provider, device *consumer,
	const iommu_fwspec *specs, unsigned int count);
extern void sun50i_domain_free(iommu_domain *core);
extern int sun50i_attach(iommu_domain *core, device *consumer,const iommu_fwspec *specs, unsigned count);
extern int sun50i_detach(iommu_domain *core, device *consumer);
extern int sun50i_map(iommu_domain *core, uint64_t iova, uint64_t paddr,size_t size, unsigned prot);
extern size_t sun50i_unmap(iommu_domain *core, uint64_t iova, size_t size);
extern uint64_t sun50i_iova_to_phys(iommu_domain *core, uint64_t iova);
extern void sun50i_flush_all(iommu_domain *core);

#endif
