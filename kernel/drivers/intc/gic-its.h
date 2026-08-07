/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_INTC_GIC_ITS_H
#define _KERNEL_DRIVERS_INTC_GIC_ITS_H

typedef struct gic_v3 gic_v3;

extern void gic_its_cpu_init(gic_v3*gic,unsigned cpu_index);

#endif
