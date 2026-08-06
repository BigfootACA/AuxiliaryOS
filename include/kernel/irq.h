/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Interrupt dispatch
 *
 * One controller-agnostic layer between the exception vector and whatever
 * interrupt controller the machine has. A driver fills in an irq_chip and
 * calls irq_set_chip(); everything else talks to the functions below and
 * never knows which controller it is talking to.
 *
 * An interrupt handler runs with interrupts masked, on the stack of whatever
 * task happened to be running, and it must not:
 *
 *   - log, because the logger allocates
 *   - allocate or free, because the allocators take locks task context holds
 *   - take any lock that task context can hold without masking interrupts
 *   - call schedule(), because task context may be holding sched_lock
 *
 * That last one is why the kernel stays non preemptible: a handler that wants
 * a reschedule sets need_resched, and schedule() runs on the way back out to
 * user mode, where no lock is held by construction.
 *
 */

#ifndef _KERNEL_IRQ_H
#define _KERNEL_IRQ_H
#ifdef __cplusplus
extern "C"{
#endif
typedef struct irq_chip irq_chip;

/*
 * Interrupt id numbering follows the GIC: 0-15 are software generated, 16-31
 * are per cpu (PPI), and 32 up are shared (SPI). A controller that numbers
 * its lines differently maps them into this space itself.
 */
#define IRQ_COUNT     1020
#define IRQ_SPI_BASE  32
#define IRQ_PPI_BASE  16

// the interrupt id the GIC returns when there was nothing to acknowledge
#define IRQ_SPURIOUS  1023

#if defined(UINT64_MAX)
typedef enum irq_type{
	IRQ_TYPE_NONE         = 0,
	IRQ_TYPE_EDGE_RISING  = 1,
	IRQ_TYPE_EDGE_FALLING = 2,
	IRQ_TYPE_EDGE_BOTH    = 3,
	IRQ_TYPE_LEVEL_HIGH   = 4,
	IRQ_TYPE_LEVEL_LOW    = 8,
}irq_type;
#define HAVE_irq_type
#endif

#if defined(HAVE_bool)
/*
 * Returns true when the interrupt was handled. A handler that returns false
 * for every registered id makes the interrupt spurious, which is reported
 * once rather than every time so a stuck line cannot flood the log.
 */
typedef bool(*irq_handler)(unsigned irq,void*arg);
#define HAVE_irq_handler

struct irq_chip{
	const char*name;
	// acknowledge and return the id to service, IRQ_SPURIOUS when there is none
	unsigned(*ack)(void);
	// signal end of interrupt for an id previously returned by ack
	void(*eoi)(unsigned irq);
	void(*enable)(unsigned irq);
	void(*disable)(unsigned irq);
	#if defined(HAVE_irq_type)
	int(*set_type)(unsigned irq,irq_type type);
	#endif
	#if defined(HAVE_uint64_t)
	int(*set_affinity)(unsigned irq,uint64_t cpu_mask);
	#endif
	// bring this cpu's part of the controller up, called on every cpu
	void(*init_cpu)(void);
};
#define HAVE_irq_chip

// kernel/kernel/irq.c: install the controller, once, from its driver
extern void irq_set_chip(irq_chip*chip);

// kernel/kernel/irq.c: true once a controller exists
extern bool irq_is_ready(void);

// kernel/kernel/irq.c: bring the calling cpu's part of the controller up
extern void irq_init_cpu(void);

/*
 * kernel/kernel/irq.c: claim an interrupt id. Multiple handlers may claim a
 * shared line; each is called and the line is handled when at least one
 * reports that it serviced the source. Returns 0 or an errno. Handlers are
 * not called until irq_enable(), and registration requires an installed
 * interrupt controller.
 */
extern int irq_register(unsigned irq,irq_handler fn,void*arg,const char*name);
extern int irq_unregister_handler(unsigned irq,irq_handler fn,void*arg);
extern int irq_unregister(unsigned irq);
extern void irq_enable(unsigned irq);
extern void irq_disable(unsigned irq);
#if defined(HAVE_irq_type)
extern int irq_set_type(unsigned irq,irq_type type);
#endif
#if defined(HAVE_uint64_t)
extern int irq_set_affinity(unsigned irq,uint64_t cpu_mask);
#endif

// kernel/kernel/irq.c: log every claimed id and how often it has fired
extern void irq_dump(void);
#endif

#if defined(HAVE_uint64_t)
// kernel/kernel/irq.c: how many interrupts this kernel has serviced
extern uint64_t irq_count(void);
#endif

#if defined(HAVE_cpu_context)
/*
 * kernel/kernel/irq.c: service one interrupt, called from the exception
 * vector by way of trap_handler.
 */
extern void irq_handle(cpu_context*ctx);
#endif

/*
 * Mask and unmask interrupts on the calling cpu. irq_save() returns the
 * previous DAIF so irq_restore() can put back exactly what was there rather
 * than unconditionally unmasking, which would enable interrupts inside a
 * region that had deliberately masked them.
 */
#if defined(HAVE_uintn_t)
extern uintn_t irq_save(void);
extern void irq_restore(uintn_t flags);
extern bool irq_enabled(void);
#endif

#ifdef __cplusplus
}
#endif
#endif
