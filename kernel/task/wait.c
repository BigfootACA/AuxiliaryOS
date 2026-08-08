/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Wait queues
 *
 * A wait queue holds tasks blocked on a condition, linked through the same
 * task.node used by the run queue (a task is on exactly one of them).
 *
 * Wake ups can always be spurious, so a waiter must re-check its condition
 * in a loop:
 *
 *     while(!condition)wait_queue_wait(&wq);
 *
 * When the condition is protected by sched_lock itself, use
 * wait_queue_add_locked() to register and observe the condition under one
 * lock hold, which closes the lost wake up window entirely.
 *
 */

#include"task.h"
#include<platform.h>

void wait_queue_add_locked(wait_queue*wq,task*t){
	if(unlikely(!wq||!t))return;
	if(unlikely(t->is_idle))return;
	/* A wake can race the caller between marking sleep and switching away. */
	if(t->queue_kind==TASK_QUEUE_READY)sched_dequeue_locked(t);
	else if(t->queue_kind==TASK_QUEUE_WAIT){
		if(t->waiting==wq)return;
		if(t->waiting)list_queue_remove(&t->waiting->waiters,&t->node);
		t->waiting=NULL;
		t->queue_kind=TASK_QUEUE_NONE;
	}
	PANIC_IF(
		t->node.prev||t->node.next,
		"task %"FMT_64" (%s) has a stale wait link",
		t->pid,t->name?:"(unnamed)"
	);
	t->state=TASK_SLEEP;
	t->waiting=wq;
	// at the tail, so waiters are woken in the order they blocked
	list_queue_push(&wq->waiters,&t->node);
	t->queue_kind=TASK_QUEUE_WAIT;
}

static int wake_locked(wait_queue*wq,bool all){
	list*l;
	int woken=0;
	if(unlikely(!wq))return 0;
	// from the head, which is the waiter that has been there longest
	while((l=list_queue_pop(&wq->waiters))){
		container_val(t,l,task,node);
		t->waiting=NULL;
		t->queue_kind=TASK_QUEUE_NONE;
		// sched_enqueue_locked re-links task.node into the run queue
		sched_enqueue_locked(t);
		woken++;
		if(!all)break;
	}
	return woken;
}

int wait_queue_wake_all_locked(wait_queue*wq){
	return wake_locked(wq,true);
}

int wait_queue_wake_one(wait_queue*wq){
	int woken;
	if(unlikely(!wq))RET(EINVAL);
	sched_lock_acquire();
	woken=wake_locked(wq,false);
	sched_lock_release();
	if(woken>0)sched_notify();
	return woken;
}

int wait_queue_wake_all(wait_queue*wq){
	int woken;
	if(unlikely(!wq))RET(EINVAL);
	sched_lock_acquire();
	woken=wait_queue_wake_all_locked(wq);
	sched_lock_release();
	if(woken>0)sched_notify();
	return woken;
}

int wait_queue_wait(wait_queue*wq){
	task*t;
	if(unlikely(!wq))RET(EINVAL);
	if(unlikely(!sched_is_enabled()))RET(ENOTSUP);
	if(unlikely(!(t=task_current())))RET(ESRCH);
	if(unlikely(t->is_idle))RET(EPERM);
	sched_lock_acquire();
	wait_queue_add_locked(wq,t);
	sched_lock_release();
	schedule();
	return 0;
}

/*
 * Sleep on wq while holding a lock of the caller's own, and take that lock
 * again on the way back.
 *
 * This is what a condition guarded by something other than sched_lock needs.
 * Registering on the queue happens under sched_lock while `guard` is still
 * held, so a wake up from whoever changes the condition cannot slip in
 * between the caller observing it and this task going to sleep. The lock
 * order is guard then sched_lock, and a waker holding guard takes sched_lock
 * the same way round.
 *
 * Returns EINTR when a signal is pending, either before sleeping or on
 * waking, so a caller can report it without a second check of its own.
 */
int wait_queue_wait_guarded(wait_queue*wq,spinlock*guard){
	task*t;
	if(unlikely(!wq||!guard))RET(EINVAL);
	if(unlikely(!sched_is_enabled()))RET(ENOTSUP);
	if(unlikely(!(t=task_current())))RET(ESRCH);
	if(unlikely(t->is_idle))RET(EPERM);
	sched_lock_acquire();
	if(signal_pending(t)){
		sched_lock_release();
		return EINTR;
	}
	wait_queue_add_locked(wq,t);
	sched_lock_release();
	spinlock_unlock(guard);
	schedule();
	spinlock_lock(guard);
	if(signal_pending(t))return EINTR;
	return 0;
}

/*
 * IRQ-facing completions need their condition lock masked as well as
 * sched_lock. Drop both masks before switching away, then reacquire the guard
 * with a fresh saved state before returning to the condition loop.
 */
int wait_queue_wait_guarded_irqsave(
	wait_queue*wq,spinlock*guard,uintn_t*flags
){
	task*t;
	if(unlikely(!wq||!guard||!flags))RET(EINVAL);
	if(unlikely(!sched_is_enabled()))RET(ENOTSUP);
	if(unlikely(!(t=task_current())))RET(ESRCH);
	if(unlikely(t->is_idle))RET(EPERM);
	sched_lock_acquire();
	if(signal_pending(t)){
		sched_lock_release();
		return EINTR;
	}
	wait_queue_add_locked(wq,t);
	sched_lock_release();
	spinlock_unlock_irqrestore(guard,*flags);
	schedule();
	*flags=spinlock_lock_irqsave(guard);
	if(signal_pending(t))return EINTR;
	return 0;
}

int wait_queue_wait_guarded_irqsave_timeout(
	wait_queue*wq,spinlock*guard,uintn_t*flags,uint64_t ms
){
	task*t;
	if(unlikely(!wq||!guard||!flags||ms==0))RET(EINVAL);
	if(unlikely(!sched_is_enabled()||!timer_is_initialized()))RET(ENOTSUP);
	if(unlikely(!(t=task_current())))RET(ESRCH);
	if(unlikely(t->is_idle))RET(EPERM);
	sched_lock_acquire();
	if(signal_pending(t)){
		sched_lock_release();
		return EINTR;
	}
	wait_queue_add_locked(wq,t);
	t->wake_at=timer_read_milliseconds()+ms;
	if(unlikely(t->wake_at==0))t->wake_at=1;
	sched_timed_add_locked(t);
	sched_lock_release();
	spinlock_unlock_irqrestore(guard,*flags);
	schedule();
	*flags=spinlock_lock_irqsave(guard);
	if(signal_pending(t))return EINTR;
	return 0;
}

int wait_queue_wait_timeout(wait_queue*wq,uint64_t ms){
	task*t;
	if(unlikely(!wq))RET(EINVAL);
	if(unlikely(ms==0))return wait_queue_wait(wq);
	if(unlikely(!sched_is_enabled()))RET(ENOTSUP);
	if(unlikely(!timer_is_initialized()))return wait_queue_wait(wq);
	if(unlikely(!(t=task_current())))RET(ESRCH);
	if(unlikely(t->is_idle))RET(EPERM);
	sched_lock_acquire();
	wait_queue_add_locked(wq,t);
	// the idle loop wakes us when the deadline passes, wake_at must not be 0
	t->wake_at=timer_read_milliseconds()+ms;
	if(unlikely(t->wake_at==0))t->wake_at=1;
	sched_timed_add_locked(t);
	sched_lock_release();
	schedule();
	return 0;
}
