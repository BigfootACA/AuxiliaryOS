/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_IOMMU_ROCKCHIP_IOMMU_H
#define KERNEL_DRIVERS_SOC_IOMMU_ROCKCHIP_IOMMU_H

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
#include <kernel/soc/clock.h>
#include <platform.h>

#define RK_MMU_DTE_ADDR          0x00U
#define RK_MMU_STATUS            0x04U
#define RK_MMU_COMMAND           0x08U
#define RK_MMU_PAGE_FAULT_ADDR   0x0cU
#define RK_MMU_ZAP_ONE_LINE      0x10U
#define RK_MMU_INT_CLEAR         0x18U
#define RK_MMU_INT_MASK          0x1cU
#define RK_MMU_INT_STATUS        0x20U

#define RK_MMU_STATUS_PAGING     BIT(0)
#define RK_MMU_STATUS_WRITE      BIT(5)
#define RK_MMU_STATUS_STALL      BIT(2)
#define RK_MMU_CMD_ENABLE        0U
#define RK_MMU_CMD_DISABLE       1U
#define RK_MMU_CMD_STALL         2U
#define RK_MMU_CMD_UNSTALL       3U
#define RK_MMU_CMD_ZAP           4U
#define RK_MMU_CMD_FAULT_DONE    5U
#define RK_MMU_CMD_RESET         6U
#define RK_MMU_IRQ_PAGE_FAULT    BIT(0)
#define RK_MMU_IRQ_BUS_ERROR     BIT(1)
#define RK_MMU_IRQ_MASK          (RK_MMU_IRQ_PAGE_FAULT|RK_MMU_IRQ_BUS_ERROR)

#define RK_DTE_VALID             BIT(0)
#define RK_PTE_VALID             BIT(0)
#define RK_PTE_READ              BIT(1)
#define RK_PTE_WRITE             BIT(2)
#define RK_TABLE_ENTRIES         1024U
#define RK_IOVA_DTE_SHIFT        22U
#define RK_IOVA_PTE_SHIFT        12U
#define RK_IOVA_DTE_MASK         0x3ffU
#define RK_IOVA_PTE_MASK         0x3ffU
#define RK_MAX_IRQS              4U
#define RK_POLL_SPINS            1000000U

typedef struct rk_iommu_hw rk_iommu_hw;
typedef struct rk_iommu_domain rk_iommu_domain;
typedef struct rk_iommu_variant rk_iommu_variant;

struct rk_iommu_variant {
	bool v2;
	uint64_t physical_mask;
};

struct rk_iommu_domain {
	iommu_domain core;
	rk_iommu_hw *hw;
	uint32_t *directory;
	dma_addr_t directory_dma;
	uint32_t *page_tables[RK_TABLE_ENTRIES];
	dma_addr_t page_table_dma[RK_TABLE_ENTRIES];
	spinlock lock;
	unsigned allocation_refs;
	unsigned attach_refs;
};

struct rk_iommu_hw {
	device *dev;
	const rk_iommu_variant *variant;
	uint8_t **bases;
	unsigned base_count;
	unsigned irqs[RK_MAX_IRQS];
	unsigned irq_count;
	clk *clocks[2];
	iommu_provider provider;
	rk_iommu_domain *shared_domain;
	mutex lock;
	bool reset_disabled;
};

extern const rk_iommu_variant rk_iommu_v1;
extern const rk_iommu_variant rk_iommu_v2;

extern uint32_t rk_iommu_read(rk_iommu_hw *hw, unsigned index, unsigned reg);
extern void rk_iommu_write(rk_iommu_hw *hw, unsigned index, unsigned reg, uint32_t value);
extern int rk_iommu_lock(rk_iommu_hw *hw);
extern iommu_domain *rk_domain_alloc(iommu_provider *provider, device *consumer,
	const iommu_fwspec *specs, unsigned int count);
extern void rk_domain_free(iommu_domain *core);
extern int rk_disable(rk_iommu_hw *hw);
extern int rk_attach(iommu_domain *core, device *consumer,const iommu_fwspec *specs, unsigned count);
extern int rk_detach(iommu_domain *core, device *consumer);
extern int rk_map(iommu_domain *core, uint64_t iova, uint64_t paddr,size_t size, unsigned prot);
extern size_t rk_unmap(iommu_domain *core, uint64_t iova, size_t size);
extern uint64_t rk_iova_to_phys(iommu_domain *core, uint64_t iova);

#endif
