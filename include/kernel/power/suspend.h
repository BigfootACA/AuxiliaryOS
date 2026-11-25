/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_POWER_SUSPEND_H
#define _KERNEL_POWER_SUSPEND_H

#include<stdbool.h>
#include<stdint.h>
#include<kernel/power/wakeup.h>

/* Call after the IRQ is live; withdraw before shutting the IRQ down. */
extern bool suspend_wake_irq_enabled(void);
extern void wake_source_set_irq(wake_source*source,bool available);
extern void wake_source_arm_irq(wake_source*source,bool armed);
extern uint64_t wake_source_signal_irq(wake_source*source);
extern void wake_source_finish_irq(wake_source*source,uint64_t event);

/* Bracket machine transitions before touching devices or firmware. */
extern void suspend_inhibit(void);
extern void suspend_allow(void);

#endif
