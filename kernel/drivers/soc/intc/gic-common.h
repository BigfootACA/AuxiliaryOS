/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_INTC_GIC_COMMON_H
#define _KERNEL_DRIVERS_INTC_GIC_COMMON_H

#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>

#define GICD_CTLR          0x0000U
#define GICD_TYPER         0x0004U
#define GICD_IIDR          0x0008U
#define GICD_TYPER2        0x000cU
#define GICD_IGROUPR       0x0080U
#define GICD_ISENABLER     0x0100U
#define GICD_ICENABLER     0x0180U
#define GICD_ISPENDR       0x0200U
#define GICD_ICPENDR       0x0280U
#define GICD_ISACTIVER     0x0300U
#define GICD_ICACTIVER     0x0380U
#define GICD_IPRIORITYR    0x0400U
#define GICD_ITARGETSR     0x0800U
#define GICD_ICFGR         0x0c00U
#define GICD_SGIR          0x0f00U
#define GICD_SETSPI_NSR    0x0040U
#define GICD_CLRSPI_NSR    0x0048U
#define GICD_IROUTER       0x6000U

#define GICD_CTLR_RWP      BIT(31)
#define GICD_CTLR_ARE_NS   BIT(4)
#define GICD_CTLR_ENABLE_G1 BIT(0)
#define GICD_CTLR_ENABLE_G1A BIT(1)

#define GICD_TYPER_LPIS      BIT(17)
#define GICD_TYPER_MBIS      BIT(16)
#define GICD_TYPER_ESPI      BIT(8)

#define GIC_INTID_SPURIOUS 1023U
#define GIC_ESPI_BASE      4096U
#define GIC_EPPI_BASE      1056U
#define GIC_PRIORITY       0xa0U
#define GIC_PRIORITY_MASK  0xf0U

typedef struct gic_common{
	void*dist;
	unsigned lines;
	unsigned version;
	spinlock lock;
}gic_common;

extern uint32_t gicd_read32(gic_common*gic,unsigned offset);
extern void gicd_write32(gic_common*gic,unsigned offset,uint32_t value);
extern uint64_t gicd_read64(gic_common*gic,unsigned offset);
extern void gicd_write64(gic_common*gic,unsigned offset,uint64_t value);
extern int gic_wait_rwp(gic_common*gic,unsigned timeout);
extern int gic_configure_irq(gic_common*gic,uint64_t hwirq,irq_type type);
extern void gic_dist_config(gic_common*gic,bool route_v2);
extern int gic_irq_domain_translate(
	irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type
);

#endif
