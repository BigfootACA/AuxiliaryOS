/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Wait queues
 *
 * A wait queue holds wait_queue_entry objects. A task has one embedded entry
 * for the traditional single-queue API and may provide additional entries
 * when it has to wait on several independent event sources at once.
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
#include"sched/handoff-private.h"

void wait_queue_remove_task_locked(task*t){
	list*node;
	if(unlikely(!t))return;
	while((node=list_queue_pop(&t->wait_entries))){
		wait_queue_entry*entry=container_of(node,wait_queue_entry,task_node);
		if(entry->queue)
			list_queue_remove(&entry->queue->waiters,&entry->queue_node);
		entry->queue=NULL;
		entry->owner=NULL;
	}
	t->waiting=NULL;
	if(t->queue_kind==TASK_QUEUE_WAIT)t->queue_kind=TASK_QUEUE_NONE;
}

static void wait_queue_add_entry_mode_locked(
	wait_queue*wq,wait_queue_entry*entry,task*t,bool exclusive
){
	wait_queue_add_entry_locked(wq,entry,t);
	if(entry->owner==t)entry->exclusive=exclusive;
}

static uint64_t wait_queue_deadline(uint64_t timeout_ms){
	uint64_t now=timer_read_milliseconds();
	return timeout_ms>UINT64_MAX-now?UINT64_MAX:now+timeout_ms;
}

void wait_queue_add_entry_locked(
	wait_queue*wq,wait_queue_entry*entry,task*t
){
	if(unlikely(!wq||!entry||!t||t->is_idle))return;
	if(unlikely(entry->queue||entry->owner))return;
	/* A wake can race the caller between marking sleep and switching away. */
	if(t->queue_kind==TASK_QUEUE_READY)sched_dequeue_locked(t);
	PANIC_IF(
		t->node.prev||t->node.next,
		"task %"FMT_64" (%s) has a stale scheduler link while waiting",
		(int64_t)t->pid,t->name?:"(unnamed)"
	);
	entry->queue=wq;
	entry->owner=t;
	list_queue_push(&wq->waiters,&entry->queue_node);
	list_queue_push(&t->wait_entries,&entry->task_node);
	if(!t->waiting)t->waiting=wq;
	t->state=TASK_SLEEP;
	t->queue_kind=TASK_QUEUE_WAIT;
}

void wait_queue_add_locked(wait_queue*wq,task*t){
	if(unlikely(!wq||!t))return;
	if(t->wait_entry.queue==wq&&t->wait_entry.owner==t)return;
	wait_queue_remove_task_locked(t);
	wait_queue_add_entry_locked(wq,&t->wait_entry,t);
}

typedef enum wait_wake_mode{
	WAIT_WAKE_ONE,
	WAIT_WAKE_EVENT,
	WAIT_WAKE_ALL,
}wait_wake_mode;

static int wake_locked(wait_queue*wq,wait_wake_mode mode){
	list*node,*next;
	bool exclusive_woken=false;
	int woken=0;
	if(unlikely(!wq))return 0;
	__atomic_add_fetch(&wq->generation,1,__ATOMIC_RELEASE);
	// from the head, which is the waiter that has been there longest
	for(node=wq->waiters.head;node;node=next){
		wait_queue_entry*entry=container_of(
			node,wait_queue_entry,queue_node
		);
		task*t=entry->owner;
		next=node->next;
		if(unlikely(!t)){
			list_queue_remove(&wq->waiters,node);
			entry->queue=NULL;
			continue;
		}
		if(mode==WAIT_WAKE_EVENT&&entry->exclusive&&exclusive_woken)continue;
		wait_queue_remove_task_locked(t);
		// re-links task.node into the run queue and preempts a CPU hog
		sched_enqueue_wake_locked(t);
		woken++;
		if(entry->exclusive)exclusive_woken=true;
		if(mode==WAIT_WAKE_ONE)break;
	}
	return woken;
}

int wait_queue_wake_all_locked(wait_queue*wq){
	return wake_locked(wq,WAIT_WAKE_ALL);
}

static void wait_queue_wake_notify(int woken){
	if(woken<=0)return;
	sched_notify();
}

int wait_queue_wake_one(wait_queue*wq){
	int woken;
	if(unlikely(!wq))RET(EINVAL);
	sched_lock_acquire();
	woken=wake_locked(wq,WAIT_WAKE_ONE);
	sched_lock_release();
	wait_queue_wake_notify(woken);
	return woken;
}

int wait_queue_wake(wait_queue*wq){
	int woken;
	if(unlikely(!wq))RET(EINVAL);
	sched_lock_acquire();
	woken=wake_locked(wq,WAIT_WAKE_EVENT);
	sched_lock_release();
	wait_queue_wake_notify(woken);
	return woken;
}

int wait_queue_wake_all(wait_queue*wq){
	int woken;
	if(unlikely(!wq))RET(EINVAL);
	sched_lock_acquire();
	woken=wait_queue_wake_all_locked(wq);
	sched_lock_release();
	wait_queue_wake_notify(woken);
	return woken;
}

int wait_queue_wake_all_context(wait_queue*wq){
	int woken;
	if(!sched_lock_held())return wait_queue_wake_all(wq);
	woken=wait_queue_wake_all_locked(wq);
	wait_queue_wake_notify(woken);
	return woken;
}

static int wait_queue_prepare_many_state(
	wait_queue_entry*entries,wait_queue*const*queues,
	const bool*exclusive,size_t count,uint64_t timeout_ms,bool timed,
	task_state state
){
	task*t;
	size_t i,j;
	if(unlikely(count&&(!entries||!queues)))RET(EINVAL);
	if(unlikely(timed&&timeout_ms==0))RET(EINVAL);
	if(unlikely(!sched_is_enabled()))RET(ENOTSUP);
	if(unlikely(!(t=task_current())))RET(ESRCH);
	if(unlikely(t->is_idle))RET(EPERM);
	for(i=0;i<count;i++){
		if(unlikely(!queues[i]))RET(EINVAL);
		for(j=0;j<i;j++)if(queues[j]==queues[i])RET(EEXIST);
		entries[i]=wait_queue_entry_initiator;
	}
	sched_lock_acquire();
	if(state!=TASK_UNINTERRUPT&&signal_pending(t)){
		sched_lock_release();
		return EINTR;
	}
	if(unlikely(t->queue_kind!=TASK_QUEUE_NONE||!list_queue_empty(&t->wait_entries))){
		sched_lock_release();
		RET(EBUSY);
	}
	/* Verification runs after this function with the task already marked
	 * asleep. An IRQ can schedule it away before sleep_prepared, so register
	 * its safe handoff wake at the same time as the source subscriptions. */
	if(sched_handoff_requested_locked(t)){
		sched_lock_release();
		return 0;
	}
	t->handoff_waitable=true;
	for(i=0;i<count;i++)wait_queue_add_entry_mode_locked(
		queues[i],&entries[i],t,exclusive&&exclusive[i]
	);
	t->state=state;
	if(timed){
		t->wake_at=wait_queue_deadline(timeout_ms);
		if(unlikely(t->wake_at==0))t->wake_at=1;
		sched_timed_add_locked(t);
	}
	sched_lock_release();
	return 0;
}

int wait_queue_prepare_many_exclusive(
	wait_queue_entry*entries,wait_queue*const*queues,
	const bool*exclusive,size_t count,uint64_t timeout_ms,bool timed
){
	return wait_queue_prepare_many_state(
		entries,queues,exclusive,count,timeout_ms,timed,TASK_SLEEP
	);
}

int wait_queue_prepare_many(
	wait_queue_entry*entries,wait_queue*const*queues,size_t count,
	uint64_t timeout_ms,bool timed
){
	return wait_queue_prepare_many_exclusive(
		entries,queues,NULL,count,timeout_ms,timed
	);
}

// deaf to signals: wait_queue_sleep_prepared() still reports one that is pending
int wait_queue_prepare_uninterruptible(
	wait_queue_entry*entry,wait_queue*wq,uint64_t timeout_ms,bool timed
){
	return wait_queue_prepare_many_state(
		entry,&wq,NULL,1,timeout_ms,timed,TASK_UNINTERRUPT
	);
}

void wait_queue_cancel_prepared(void){
	task*t=task_current();
	if(unlikely(!t||t->is_idle))return;
	sched_lock_acquire();
	if(t->queue_kind==TASK_QUEUE_READY)sched_dequeue_locked(t);
	wait_queue_remove_task_locked(t);
	t->handoff_waitable=false;
	/* Passing a zero deadline removes an existing timed-queue entry. */
	t->wake_at=0;
	sched_timed_add_locked(t);
	t->state=TASK_RUNNING;
	sched_lock_release();
}

int wait_queue_sleep_prepared(void){
	task*t=task_current();
	int ret;
	if(unlikely(!t||t->is_idle))RET(EPERM);
	/* The prepared-wait contract requires all source guards to be released
	 * before sleeping. Poll/epoll/futex retain references, not source locks. */
	sched_lock_acquire();
	bool freeze=sched_handoff_requested_locked(t);
	if(!freeze)t->handoff_waitable=true;
	sched_lock_release();
	if(freeze){
		wait_queue_cancel_prepared();
		sched_handoff_checkpoint();
		return signal_pending(t)?EINTR:0;
	}
	schedule();
	ret=signal_pending(t)?EINTR:0;
	/* Every wake path must have detached all subscriptions and deadlines. */
	sched_lock_acquire();
	t->handoff_waitable=false;
	PANIC_IF(
		!list_queue_empty(&t->wait_entries)||t->timed_queued,
		"task %"FMT_64" (%s) returned with stale wait subscriptions",
		(int64_t)t->pid,t->name?:"(unnamed)"
	);
	sched_lock_release();
	sched_handoff_checkpoint();
	return ret;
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
 * As wait_queue_wait_guarded, deaf to signals: for a short wait that must
 * not end before its condition does, which a pending signal would
 * otherwise turn into a spin. A wake up still ends it, so the caller looks
 * at its condition again.
 */
int wait_queue_wait_guarded_uninterruptible(wait_queue*wq,spinlock*guard){
	task*t;
	if(unlikely(!wq||!guard))RET(EINVAL);
	if(unlikely(!sched_is_enabled()))RET(ENOTSUP);
	if(unlikely(!(t=task_current())))RET(ESRCH);
	if(unlikely(t->is_idle))RET(EPERM);
	sched_lock_acquire();
	wait_queue_add_locked(wq,t);
	t->state=TASK_UNINTERRUPT;
	sched_lock_release();
	spinlock_unlock(guard);
	schedule();
	spinlock_lock(guard);
	return 0;
}

int wait_queue_wait_guarded_timeout(
	wait_queue*wq,spinlock*guard,uint64_t ms
){
	task*t;
	uint64_t deadline;
	if(unlikely(!wq||!guard||!ms))RET(EINVAL);
	if(unlikely(!sched_is_enabled()||!timer_is_initialized()))
		return wait_queue_wait_guarded(wq,guard);
	if(unlikely(!(t=task_current())))RET(ESRCH);
	if(unlikely(t->is_idle))RET(EPERM);
	deadline=wait_queue_deadline(ms);
	sched_lock_acquire();
	if(signal_pending(t)){
		sched_lock_release();
		return EINTR;
	}
	wait_queue_add_locked(wq,t);
	t->wake_at=deadline?:1;
	sched_timed_add_locked(t);
	sched_lock_release();
	spinlock_unlock(guard);
	schedule();
	spinlock_lock(guard);
	if(signal_pending(t))return EINTR;
	if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
	return 0;
}

/*
 * IRQ-facing completions need their condition lock masked as well as
 * sched_lock. Drop both masks before switching away, then reacquire the guard
 * with a fresh saved state before returning to the condition loop.
 */
static int wait_queue_wait_guarded_irqsave_signal(
	wait_queue*wq,spinlock*guard,uintn_t*flags,bool fatal
){
	task*t;
	if(unlikely(!wq||!guard||!flags))RET(EINVAL);
	if(unlikely(!sched_is_enabled()))RET(ENOTSUP);
	if(unlikely(!(t=task_current())))RET(ESRCH);
	if(unlikely(t->is_idle))RET(EPERM);
	sched_lock_acquire();
	if(fatal?signal_pending_fatal(t):signal_pending(t)){
		sched_lock_release();
		return EINTR;
	}
	wait_queue_add_locked(wq,t);
	sched_lock_release();
	spinlock_unlock_irqrestore(guard,*flags);
	schedule();
	*flags=spinlock_lock_irqsave(guard);
	if(fatal?signal_pending_fatal(t):signal_pending(t))return EINTR;
	return 0;
}

int wait_queue_wait_guarded_irqsave(
	wait_queue*wq,spinlock*guard,uintn_t*flags
){
	return wait_queue_wait_guarded_irqsave_signal(wq,guard,flags,false);
}

int wait_queue_wait_guarded_irqsave_killable(
	wait_queue*wq,spinlock*guard,uintn_t*flags
){
	return wait_queue_wait_guarded_irqsave_signal(wq,guard,flags,true);
}

// as wait_queue_wait_guarded_uninterruptible, for a guard taken with IRQs masked
int wait_queue_wait_guarded_irqsave_uninterruptible(
	wait_queue*wq,spinlock*guard,uintn_t*flags
){
	task*t;
	if(unlikely(!wq||!guard||!flags))RET(EINVAL);
	if(unlikely(!sched_is_enabled()))RET(ENOTSUP);
	if(unlikely(!(t=task_current())))RET(ESRCH);
	if(unlikely(t->is_idle))RET(EPERM);
	sched_lock_acquire();
	wait_queue_add_locked(wq,t);
	t->state=TASK_UNINTERRUPT;
	sched_lock_release();
	spinlock_unlock_irqrestore(guard,*flags);
	schedule();
	*flags=spinlock_lock_irqsave(guard);
	return 0;
}

int wait_queue_wait_guarded_uninterruptible_timeout(
	wait_queue*wq,spinlock*guard,uint64_t ms
){
	task*t;
	uint64_t deadline;
	if(unlikely(!wq||!guard||!ms))RET(EINVAL);
	if(unlikely(!sched_is_enabled()||!timer_is_initialized()))RET(ENOTSUP);
	if(unlikely(!(t=task_current())))RET(ESRCH);
	if(unlikely(t->is_idle))RET(EPERM);
	deadline=wait_queue_deadline(ms);
	sched_lock_acquire();
	wait_queue_add_locked(wq,t);
	t->state=TASK_UNINTERRUPT;
	t->wake_at=deadline;
	if(unlikely(t->wake_at==0))t->wake_at=1;
	sched_timed_add_locked(t);
	sched_lock_release();
	spinlock_unlock(guard);
	schedule();
	spinlock_lock(guard);
	return timer_read_milliseconds()>=deadline?ETIMEDOUT:0;
}

int wait_queue_wait_guarded_irqsave_timeout(
	wait_queue*wq,spinlock*guard,uintn_t*flags,uint64_t ms
){
	task*t;
	uint64_t deadline;
	if(unlikely(!wq||!guard||!flags||ms==0))RET(EINVAL);
	if(unlikely(!sched_is_enabled()||!timer_is_initialized()))RET(ENOTSUP);
	if(unlikely(!(t=task_current())))RET(ESRCH);
	if(unlikely(t->is_idle))RET(EPERM);
	deadline=wait_queue_deadline(ms);
	sched_lock_acquire();
	if(signal_pending(t)){
		sched_lock_release();
		return EINTR;
	}
	wait_queue_add_locked(wq,t);
	t->wake_at=deadline;
	if(unlikely(t->wake_at==0))t->wake_at=1;
	sched_timed_add_locked(t);
	sched_lock_release();
	spinlock_unlock_irqrestore(guard,*flags);
	schedule();
	*flags=spinlock_lock_irqsave(guard);
	/*
	 * A normal completion wake removes the timeout through the run-queue
	 * path. A timeout wake can leave the deadline recorded if the task was
	 * resumed without that helper; clear it while the guard is held so the
	 * task cannot later wake against a stale deadline.
	 */
	sched_lock_acquire();
	sched_timed_remove_locked(t);
	t->wake_at=0;
	sched_lock_release();
	if(signal_pending(t))return EINTR;
	if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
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
	t->wake_at=wait_queue_deadline(ms);
	if(unlikely(t->wake_at==0))t->wake_at=1;
	sched_timed_add_locked(t);
	sched_lock_release();
	schedule();
	return 0;
}
