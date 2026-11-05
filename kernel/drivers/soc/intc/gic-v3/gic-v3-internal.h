/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _GIC_V3_INTERNAL_H
#define _GIC_V3_INTERNAL_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/context.h>
#include<kernel/task/task.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/cpu.h>
#include<kernel/core/irq.h>
#include<platform.h>
#include"../gic-common.h"
#include"../gic-its.h"
#include"../gic-v3.h"

#define GICD_PIDR2             0xffe8U
#define GICD_PIDR2_ARCH_MASK   0xf0U
#define GICD_PIDR2_ARCH_V3     0x30U
#define GICD_PIDR2_ARCH_V4     0x40U
#define GICD_IGROUPRNE         0x1000U
#define GICD_ISENABLERNE       0x1200U
#define GICD_ICENABLERNE       0x1400U
#define GICD_ISPENDRNE         0x1600U
#define GICD_ICPENDRNE         0x1800U
#define GICD_ISACTIVERNE       0x1a00U
#define GICD_ICACTIVERNE       0x1c00U
#define GICD_IPRIORITYRNE      0x2000U
#define GICD_ICFGRNE           0x3000U
#define GICD_IROUTERNE         0x8000U

#define GICR_CTLR              0x0000U
#define GICR_TYPER             0x0008U
#define GICR_WAKER             0x0014U
#define GICR_PROPBASER         0x0070U
#define GICR_PENDBASER         0x0078U
#define GICR_TYPER_PLPIS       BIT(0)
#define GICR_TYPER_VLPIS       BIT(1)
#define GICR_TYPER_LAST        BIT(4)
#define GICR_WAKER_SLEEP       BIT(1)
#define GICR_WAKER_ASLEEP      BIT(2)
#define GICR_CTLR_ENABLE_LPIS  BIT(0)
#define GICR_CTLR_CES          BIT(1)
#define GICR_CTLR_RWP          BIT(3)
#define GICR_SGI_BASE          0x10000U
#define GICR_FRAME_SIZE        0x20000U
#define GICR_VLPI_FRAME_SIZE   0x40000U
#define GICR_VLPI_BASE         0x20000U
#define GICR_VPROPBASER        0x0070U
#define GICR_VPENDBASER        0x0078U
#define GICR_VPENDBASER_VALID  (1ULL<<63)
#define GICR_VPENDBASER_DIRTY  (1ULL<<60)

#define GICR_BASER_SHAREABLE   (1ULL<<10)
#define GICR_BASER_CACHEABLE   (7ULL<<7)
#define GICR_PENDBASER_PTZ     (1ULL<<62)
#define GIC_LPI_GROUP1         BIT(1)
#define GIC_LPI_ENABLED        BIT(0)
#define GIC_LPI_TABLE_ALIGN    SIZE_64KB

#if defined(__aarch64__)
struct gic_v3{
	gic_common common;
	device*dev;
	device_mem*redists;
	uint64_t redist_stride;
	unsigned espis;
	unsigned eppis;
	unsigned lpi_id_bits;
	bool lpis;
	bool lpi_ready;
	bool lpi_props_external;
	uint8_t*lpi_props;
	dma_addr_t lpi_props_dma;
	void**lpi_pending;
	bool*lpi_pending_external;
	dma_addr_t*lpi_pending_dma;
	spinlock lpi_lock;
	irq_chip chip;
	irq_domain*domain;
};

extern void*gic_v3_current_rdist(gic_v3*gic,uint64_t*phys);
/* The physical redistributor frame matching a CPU's affinity. */
extern bool gic_v3_cpu_redistributor(gic_v3*gic,unsigned index,uint64_t*phys);
extern uint64_t gic_v3_ack(irq_chip*chip);
extern uint64_t gic_v3_hwirq(irq_chip*chip,uint64_t token);
extern void gic_v3_eoi(irq_data*data,uint64_t token);
extern void gic_v3_enable(irq_data*data);
extern void gic_v3_disable(irq_data*data);
extern int gic_v3_get_state(irq_data*data,irqchip_irq_state which,bool*state);
extern int gic_v3_set_state(irq_data*data,irqchip_irq_state which,bool state);
extern int gic_v3_set_type(irq_data*data,irq_type type);
extern int gic_v3_set_affinity(irq_data*data,uint64_t cpu_mask);
extern int gic_v3_send_ipi(irq_chip*chip,unsigned sgi,uint64_t cpu_mask);
extern void gic_v3_init_cpu(irq_chip*chip);
extern int gic_v3_init_rdist(gic_v3*gic,void*rdist);
extern const irq_domain_ops gic_v3_domain_ops;
extern unsigned gic_v3_eppi_count(gic_v3*gic);
#else
struct gic_v3{
	unsigned unused;
};
#endif

extern int gic_v3_probe(device*dev);

#endif
