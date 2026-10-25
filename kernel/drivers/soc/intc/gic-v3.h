/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_INTC_GIC_V3_H
#define _KERNEL_DRIVERS_INTC_GIC_V3_H

#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/irq.h>

typedef struct gic_v3 gic_v3;
typedef struct device device;

extern void gic_v3_preserve_boot_tables(void);
extern int gic_v3_lpi_prepare(gic_v3*gic);
extern int gic_v3_lpi_set_enabled(gic_v3*gic,uint32_t intid,bool enabled);
extern int gic_v3_collection_target(
	gic_v3*gic,unsigned cpu_index,bool physical,uint64_t*target
);
extern irq_domain*gic_v3_irq_domain(gic_v3*gic);
extern unsigned gic_v3_lpi_id_bits(gic_v3*gic);
extern int gic_v3_mbi_init(device*dev,irq_domain*parent);

#endif
