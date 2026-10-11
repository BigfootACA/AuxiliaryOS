/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_CORE_IRQ_RETIREMENT_H
#define KERNEL_CORE_IRQ_RETIREMENT_H

#include<defines.h>
#include<stdint.h>
#include<list.h>

struct irq_domain;
typedef struct irq_retirement_state irq_retirement_state;

/* Capture runs before freeze. Stop consumes only captured values, after all
 * DMA producers and secondary CPUs have stopped and local IRQs are masked. */
struct irq_retirement_state{
	struct irq_domain*primary;
	int(*stop)(const irq_retirement_state*state);
	void*context;
	void(*release)(irq_retirement_state*state);
	uint64_t data[8];
};

typedef struct irq_retirement_provider{
	list node;
	const char*name;
	int(*capture)(irq_retirement_state*state);
}irq_retirement_provider;

extern int irq_retirement_register(irq_retirement_provider*provider);
extern int irq_retirement_unregister(irq_retirement_provider*provider);
extern int irq_retirement_capture(irq_retirement_state*state);
extern int irq_retirement_stop(const irq_retirement_state*state);
extern void irq_retirement_release(irq_retirement_state*state);

#endif
