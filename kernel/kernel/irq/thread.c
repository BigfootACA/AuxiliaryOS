/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Threaded interrupts, see <kernel/core/irq-thread.h>
 *
 * Each one is an action on its line whose handler masks the line and
 * wakes a kernel task of its own; the task unmasks it once its function
 * has run. How many such tasks hold the line masked is counted on the
 * line, under one lock, so that a shared line is unmasked by the last of
 * them only, and an interrupt being freed unmasks it only for whoever
 * else is left on it. The line is unmasked with the lock let go, as a
 * chip behind a slow bus may sleep to do it: nothing can mask it again
 * meanwhile, as nothing comes in on a masked line.
 */
#define TAG "irq"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/irq-thread.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/wait-event.h>
#include"irq-private.h"

struct irq_thread{
	unsigned irq;
	irq_hard_fn hard;
	irq_thread_fn fn;
	void*arg;
	task*thread;
	wait_queue wait;
	// the hard handler asked for the thread to run
	bool pending;
	// this one holds the line masked, under irq_thread_lock
	bool masked;
};

static spinlock irq_thread_lock=spinlock_initiator;

// t's hold on its line given up: whether the line is to be unmasked now, irq_thread_lock held
static bool unmask_locked(irq_thread*t){
	struct irq_desc*d=&irqs[t->irq];
	if(!t->masked)return false;
	t->masked=false;
	if(WARN_ON(!d->thread_masks))return false;
	// the last to let go, on a line somebody still handles
	return !--d->thread_masks&&__atomic_load_n(&d->actions,__ATOMIC_ACQUIRE);
}

static void unmask(irq_thread*t){
	uintn_t flags=spinlock_lock_irqsave(&irq_thread_lock);
	bool enable=unmask_locked(t);
	spinlock_unlock_irqrestore(&irq_thread_lock,flags);
	if(enable)irq_enable(t->irq);
}

static bool irq_thread_hard(unsigned irq,void*arg){
	irq_thread*t=arg;
	irq_thread_ret r=t->hard?t->hard(irq,t->arg):IRQ_THREAD_WAKE;
	uintn_t flags;
	if(r==IRQ_THREAD_NONE)return false;
	if(r==IRQ_THREAD_HANDLED)return true;
	flags=spinlock_lock_irqsave(&irq_thread_lock);
	if(!t->masked){
		t->masked=true;
		if(!irqs[irq].thread_masks++)irq_disable(irq);
	}
	spinlock_unlock_irqrestore(&irq_thread_lock,flags);
	__atomic_store_n(&t->pending,true,__ATOMIC_RELEASE);
	(void)wait_queue_wake_all(&t->wait);
	return true;
}

static int irq_thread_main(void*arg){
	irq_thread*t=arg;
	for(;;){
		(void)wait_event(&t->wait,__atomic_load_n(&t->pending,__ATOMIC_ACQUIRE)||kthread_should_stop());
		if(kthread_should_stop())break;
		__atomic_store_n(&t->pending,false,__ATOMIC_RELEASE);
		t->fn(t->irq,t->arg);
		unmask(t);
	}
	return 0;
}

irq_thread*irq_request_threaded(
	unsigned irq,irq_hard_fn hard,irq_thread_fn thread_fn,void*arg,
	const char*name,int priority
){
	irq_thread*t;
	int r;
	if(unlikely(!irq_number_valid(irq)||!thread_fn)){
		errno=EINVAL;
		return NULL;
	}
	if(unlikely(!(t=zalloc(sizeof(*t))))){
		errno=ENOMEM;
		return NULL;
	}
	t->irq=irq;
	t->hard=hard;
	t->fn=thread_fn;
	t->arg=arg;
	t->wait=(wait_queue)wait_queue_initiator("irq-thread");
	if(!(t->thread=task_create_kernel_ex(name?:"irq-thread",irq_thread_main,t,priority,false))){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=task_start(t->thread))){
		task_free(t->thread);
		goto fail;
	}
	if((r=irq_register(irq,irq_thread_hard,t,name))){
		(void)kthread_stop(t->thread);
		goto fail;
	}
	/*
	 * Unmasked unless another thread on a shared line holds it masked: a
	 * level interrupt still asserted would come straight back, its hard
	 * handler masking nothing more. The last of those unmasks it, seeing
	 * this action on the line now.
	 *
	 * Unlike the unmasking of a thread, the line may be live while this
	 * looks, others on it coming in: one may mask it after the look and
	 * before the enable, which would undo its mask. Looked at again under
	 * the lock once enabled, a mask held then is put back, as the hard
	 * handler masks, under the lock; one let go of meanwhile unmasks it
	 * after.
	 */
	{
		uintn_t flags=spinlock_lock_irqsave(&irq_thread_lock);
		bool enable=!irqs[irq].thread_masks;
		spinlock_unlock_irqrestore(&irq_thread_lock,flags);
		if(enable){
			irq_enable(irq);
			flags=spinlock_lock_irqsave(&irq_thread_lock);
			if(irqs[irq].thread_masks)irq_disable(irq);
			spinlock_unlock_irqrestore(&irq_thread_lock,flags);
		}
	}
	return t;
fail:
	free(t);
	errno=r;
	return NULL;
}

void irq_free_threaded(irq_thread*t){
	uintn_t flags;
	bool enable;
	if(!t)return;
	// no hard handler runs after this, so nothing masks the line for t again
	(void)irq_unregister_handler(t->irq,irq_thread_hard,t);
	(void)kthread_stop(t->thread);
	// a mask the thread was not woken to give back, as it was stopped first
	flags=spinlock_lock_irqsave(&irq_thread_lock);
	enable=unmask_locked(t);
	spinlock_unlock_irqrestore(&irq_thread_lock,flags);
	if(enable)irq_enable(t->irq);
	free(t);
}
