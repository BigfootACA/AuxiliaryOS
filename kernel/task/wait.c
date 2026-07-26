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
	t->state=TASK_SLEEP;
	t->waiting=wq;
	list_obj_add(&wq->waiters,&t->node);
}

static int wake_locked(wait_queue*wq,bool all){
	list*l,*n;
	int woken=0;
	if(unlikely(!wq))return 0;
	if(!(l=list_first(wq->waiters)))return 0;
	do{
		n=list_next(l);
		container_val(t,l,task,node);
		list_obj_strip(&wq->waiters,&t->node);
		t->waiting=NULL;
		// sched_enqueue_locked re-links task.node into the run queue
		sched_enqueue_locked(t);
		woken++;
		if(!all)break;
	}while((l=n));
	return woken;
}

int wait_queue_wake_one(wait_queue*wq){
	int woken;
	if(unlikely(!wq))RET(EINVAL);
	spinlock_lock(&sched_lock);
	woken=wake_locked(wq,false);
	spinlock_unlock(&sched_lock);
	if(woken>0)cpu_send();
	return woken;
}

int wait_queue_wake_all(wait_queue*wq){
	int woken;
	if(unlikely(!wq))RET(EINVAL);
	spinlock_lock(&sched_lock);
	woken=wake_locked(wq,true);
	spinlock_unlock(&sched_lock);
	if(woken>0)cpu_send();
	return woken;
}

int wait_queue_wait(wait_queue*wq){
	task*t;
	if(unlikely(!wq))RET(EINVAL);
	if(unlikely(!sched_is_enabled()))RET(ENOTSUP);
	if(unlikely(!(t=task_current())))RET(ESRCH);
	if(unlikely(t->is_idle))RET(EPERM);
	spinlock_lock(&sched_lock);
	wait_queue_add_locked(wq,t);
	spinlock_unlock(&sched_lock);
	schedule();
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
	spinlock_lock(&sched_lock);
	wait_queue_add_locked(wq,t);
	// the idle loop wakes us when the deadline passes, wake_at must not be 0
	t->wake_at=timer_read_milliseconds()+ms;
	if(unlikely(t->wake_at==0))t->wake_at=1;
	sched_timed_add_locked();
	spinlock_unlock(&sched_lock);
	schedule();
	return 0;
}
