/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_KERNEL_IRQ_PRIVATE_H
#define _KERNEL_KERNEL_IRQ_PRIVATE_H

#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>

struct irq_action{
	irq_handler fn;
	void*arg;
	const char*name;
	uint64_t count;
	struct irq_action*next;
	bool allocated;
	bool retired;
	bool reclaimable;
	bool exclusive;
};

struct irq_desc{
	irq_data data;
	struct irq_action*actions;
	uint64_t count;
	unsigned readers;
	uint32_t window;
	uint32_t unhandled;
	// threads of thread.c that have the line masked while they run, under irq_thread_lock
	uint16_t thread_masks;
	bool enabled;
	bool unhandled_reported;
};

/* Like Linux note_interrupt(): disable only lines that are almost never claimed. */
#define IRQ_UNHANDLED_WINDOW 100000U
#define IRQ_UNHANDLED_LIMIT 99900U

extern struct irq_desc irqs[IRQ_COUNT];
/* One table of IRQ_COUNT counters for each CPU that was started, never freed. */
extern uint64_t*irq_cpu_counts[IRQ_STAT_CPU_COUNT];
extern spinlock irq_action_lock;
extern irq_domain*primary_domain;
extern irq_chip*primary_chip;
extern unsigned irq_domain_readers;
extern uint64_t irqs_total;
extern uint64_t irqs_spurious;
extern bool spurious_reported;

extern bool irq_number_valid(unsigned irq);
extern bool irq_domain_admits(irq_domain *domain);
extern void irq_reap_actions_locked(void);
extern bool irq_action_unlink(struct irq_desc *d, struct irq_action *target);
extern bool irq_action_synchronize_reap(struct irq_desc *d, struct irq_action *a);
extern bool irq_action_reap(struct irq_action *a);
extern bool irq_dispatch_actions(struct irq_desc *d, unsigned int irq);
extern void irq_domain_reader_enter(void);
extern void irq_domain_reader_exit(void);
extern bool irq_domain_reader_enter_irq(unsigned irq,irq_data**data);

#endif
