/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Kernel timers, see <kernel/task/ktimer.h>
 *
 * One kernel task keeps the armed timers in deadline order and sleeps
 * until the first is due, or until an earlier one is armed. A timer's
 * function runs with the lock dropped; cancelling one waits for its
 * function, so its owner may free it once cancelled.
 */
#define TAG "ktimer"
#include<defines.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/spinlock.h>
#include<kernel/time/timer.h>
#include<kernel/task/task-api.h>
#include<kernel/task/ktimer.h>
#include<kernel/task/handoff.h>

static spinlock ktimer_lock=spinlock_initiator;
// armed timers, soonest first
static list_queue ktimer_queue=list_queue_initiator;
static wait_queue ktimer_wait=wait_queue_initiator("ktimer");
// the timer whose function runs now, and those waiting for it to end
static ktimer*ktimer_running;
static bool ktimer_thread_ready;
static wait_queue ktimer_done=wait_queue_initiator("ktimer-done");

static void unlink_locked(ktimer*timer){
	if(!timer->armed)return;
	list_queue_remove(&ktimer_queue,&timer->node);
	timer->armed=false;
}

// the task that runs them, so that a function cancelling its own timer is not waited for by itself
static task*ktimer_thread;

/*
 * The lock is taken with IRQs masked throughout, so that a timer may be
 * armed from an interrupt handler, as a delayed work item is.
 */
void ktimer_arm(ktimer*timer,uint64_t due){
	list*l;
	bool first;
	uintn_t flags=spinlock_lock_irqsave(&ktimer_lock);
	unlink_locked(timer);
	timer->due=due;
	for(l=ktimer_queue.head;l;l=list_next(l))
		if(container_of(l,ktimer,node)->due>due)break;
	list_queue_insert_before(&ktimer_queue,l,&timer->node);
	timer->armed=true;
	first=ktimer_queue.head==&timer->node;
	spinlock_unlock_irqrestore(&ktimer_lock,flags);
	// the task sleeps until the old first one, an earlier one has to wake it
	if(first)wait_queue_wake_all(&ktimer_wait);
}

bool ktimer_disarm(ktimer*timer){
	bool armed;
	uintn_t flags=spinlock_lock_irqsave(&ktimer_lock);
	armed=timer->armed;
	unlink_locked(timer);
	spinlock_unlock_irqrestore(&ktimer_lock,flags);
	return armed;
}

void ktimer_cancel(ktimer*timer){
	uintn_t flags=spinlock_lock_irqsave(&ktimer_lock);
	unlink_locked(timer);
	/*
	 * Its own function cancelling it has nothing to wait for but itself. A
	 * signal pending, as at exit, must not turn the wait into a spin
	 * holding the lock.
	 */
	if(!ktimer_thread_ready||task_current()!=ktimer_thread)
		while(ktimer_running==timer)
		(void)wait_queue_wait_guarded_irqsave_uninterruptible(&ktimer_done,&ktimer_lock,&flags);
	spinlock_unlock_irqrestore(&ktimer_lock,flags);
}

static int ktimer_task(void*arg){
	uintn_t flags;
	(void)arg;
	flags=spinlock_lock_irqsave(&ktimer_lock);
	for(;;){
		ktimer*timer=ktimer_queue.head?container_of(ktimer_queue.head,ktimer,node):NULL;
		uint64_t now=timer_read_milliseconds();
		// waiting where a kexec or firmware handoff can freeze it, which it never could
		if(!timer){
			(void)sched_handoff_wait(&ktimer_wait,&ktimer_lock,&flags,0);
			continue;
		}
		if(timer->due>now){
			(void)sched_handoff_wait(&ktimer_wait,&ktimer_lock,&flags,timer->due-now);
			continue;
		}
		unlink_locked(timer);
		ktimer_running=timer;
		spinlock_unlock_irqrestore(&ktimer_lock,flags);
		timer->fn(timer);
		flags=spinlock_lock_irqsave(&ktimer_lock);
		ktimer_running=NULL;
		wait_queue_wake_all(&ktimer_done);
	}
	return 0;
}

static void ktimer_init(void){
	task*t=task_create_kernel("ktimer",ktimer_task,NULL);
	if(!t){
		log_error("cannot start the kernel timer task");
		return;
	}
	ktimer_thread=t;
	ktimer_thread_ready=true;
	if(task_start(t)){
		log_error("cannot start the kernel timer task");
		ktimer_thread_ready=false;
		ktimer_thread=NULL;
		task_free(t);
	}
}

REGISTER_TASK_INIT(ktimer_init);
