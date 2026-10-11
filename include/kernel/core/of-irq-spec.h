/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_CORE_OF_IRQ_SPEC_H
#define KERNEL_CORE_OF_IRQ_SPEC_H

#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>

/* Parse only; neither allocate a mapping nor configure/enable an interrupt. */
extern int of_irq_parse_spec(of_node*node,int index,irq_fwspec*spec);

#endif
