/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_POWER_SUSPEND_H
#define _KERNEL_POWER_SUSPEND_H

#include<stdbool.h>
#include<stdint.h>
#include<kernel/power/wakeup.h>

/*
 * IRQ wake sources. A driver registers its source once, at probe, when
 * suspend_wake_irq_configured() holds (s2idle_backend), and requests the IRQ
 * with wake_source_set_irq() after the IRQ is live; it withdraws before
 * shutting the IRQ down. The request and its arm state count for s2idle only
 * while suspend_wake_irq_enabled(), which the reboot deadline (reboot_timeout=)
 * keeps false. wake_irq_reevaluate() runs whenever the deadline is cancelled
 * or armed again: cancelling applies every kept request once; arming again
 * withdraws them but keeps them, so the next cancel restores them. Drivers
 * are never asked to register twice.
 */
extern bool suspend_wake_irq_configured(void);
extern bool suspend_wake_irq_enabled(void);
extern void wake_irq_reevaluate(void);
extern void wake_source_set_irq(wake_source*source,bool available);
extern void wake_source_arm_irq(wake_source*source,bool armed);
extern uint64_t wake_source_signal_irq(wake_source*source);
extern void wake_source_finish_irq(wake_source*source,uint64_t event);

/* Bracket machine transitions before touching devices or firmware. */
extern void suspend_inhibit(void);
/*
 * As suspend_inhibit(), but gives up with ETIMEDOUT once timeout_ms pass
 * (0: never) while a cycle, its device phase included, still runs. The
 * inhibitor is taken either way, so the caller always calls suspend_allow().
 */
extern int suspend_inhibit_timeout(uint64_t timeout_ms);
/* The bound kexec, boot-exit and reboot wait for a running cycle: 10 s.
 * Past it, a reboot or power-off proceeds while devices may still be
 * suspended or in a callback; its notifiers must not rely on them. */
extern int suspend_inhibit_transition(void);
extern void suspend_allow(void);

#endif
