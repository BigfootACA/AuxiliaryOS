/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef ARCH_ARM64_HYP_TIMER_H
#define ARCH_ARM64_HYP_TIMER_H

#include<kernel/core/irq.h>

/* Resolve the hypervisor physical timer through the architected DT binding.
 * IRQ domain readiness is required; this does not claim or enable the IRQ. */
extern int arm64_hyp_timer_get_irq(unsigned*irq,irq_type*type);
extern int arm64_virtual_timer_get_irq(unsigned*irq,irq_type*type);

#endif
