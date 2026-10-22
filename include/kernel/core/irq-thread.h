/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Threaded interrupts, as Linux's request_threaded_irq with IRQF_ONESHOT
 *
 * The line's handler runs hard, in the interrupt, and may look at the
 * device without sleeping: it returns IRQ_THREAD_WAKE for the thread to
 * run, IRQ_THREAD_HANDLED when it dealt with the interrupt itself, or
 * IRQ_THREAD_NONE when the interrupt was not its device's. No hard handler
 * at all wakes the thread every time. While the thread runs, the line
 * stays masked, so that a level interrupt is not taken again before the
 * device has been seen to; it is unmasked once the thread is done, unless
 * the interrupt is being freed meanwhile. A line shared by several of
 * them is unmasked when the last of their threads is done with it.
 *
 * The thread may sleep, as for an I2C or SPMI transfer, and runs at the
 * priority asked for. The line is enabled once the interrupt is
 * requested; irq_free_threaded() unregisters the handler, waits for any
 * that is running, and stops the thread.
 */
#ifndef _KERNEL_CORE_IRQ_THREAD_H
#define _KERNEL_CORE_IRQ_THREAD_H
#include<stdbool.h>

typedef struct irq_thread irq_thread;

typedef enum irq_thread_ret{
	IRQ_THREAD_NONE,
	IRQ_THREAD_HANDLED,
	IRQ_THREAD_WAKE,
}irq_thread_ret;

typedef irq_thread_ret(*irq_hard_fn)(unsigned irq,void*arg);
typedef void(*irq_thread_fn)(unsigned irq,void*arg);

/*
 * thread_fn run in a kernel task of its own at priority, named name, each
 * time hard (or, NULL, every interrupt) asks for it: the handle, or NULL
 * with errno set.
 */
extern irq_thread*irq_request_threaded(
	unsigned irq,irq_hard_fn hard,irq_thread_fn thread_fn,void*arg,
	const char*name,int priority
);
// handler gone, thread stopped, and the handle freed; the line is left masked if nobody else has it
extern void irq_free_threaded(irq_thread*t);

#endif
