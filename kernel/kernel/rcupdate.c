/* SPDX-License-Identifier: GPL-2.0-only */
#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<kernel/core/initdata.h>
#include<kernel/core/rcupdate.h>
#include<kernel/task/task.h>
#include<kernel/task/workqueue.h>

static spinlock rcu_lock=spinlock_initiator;
static unsigned readers;
static struct rcu_head*pending;
static struct rcu_head**tail=&pending;
static workqueue*rcu_wq;
static void rcu_work_fn(work_struct*work);
static DECLARE_WORK(rcu_work,rcu_work_fn);

void rcu_run_deferred(void){
	(void)queue_work(rcu_wq,&rcu_work);
}

/*
 * Readers run under sched_lock too, as security hooks do, so rcu_lock never
 * encloses a wake and the worker is only woken once sched_lock is let go.
 * A reader that starts before it runs queues it again on its way out.
 */
static void rcu_wake_worker(void){
	if(!sched_unlock_defer(SCHED_UNLOCK_RCU))rcu_run_deferred();
}

void rcu_read_lock(void){
	uintn_t flags=spinlock_lock_irqsave(&rcu_lock);
	assert(readers<UINT_MAX);
	readers++;
	spinlock_unlock_irqrestore(&rcu_lock,flags);
}

void rcu_read_unlock(void){
	uintn_t flags=spinlock_lock_irqsave(&rcu_lock);
	assert(readers);
	bool wake=!--readers&&pending;
	spinlock_unlock_irqrestore(&rcu_lock,flags);
	if(wake)rcu_wake_worker();
}

void call_rcu(struct rcu_head*head,void(*func)(struct rcu_head*head)){
	uintn_t flags=spinlock_lock_irqsave(&rcu_lock);
	head->next=NULL;
	head->func=func;
	*tail=head;
	tail=&head->next;
	bool wake=!readers;
	spinlock_unlock_irqrestore(&rcu_lock,flags);
	if(wake)rcu_wake_worker();
}

static void rcu_work_fn(work_struct*work){
	struct rcu_head*batch;
	uintn_t flags=spinlock_lock_irqsave(&rcu_lock);
	(void)work;
	/* Detaching at zero readers is the grace period for this entire batch. */
	batch=readers?NULL:pending;
	if(batch){
		pending=NULL;
		tail=&pending;
	}
	spinlock_unlock_irqrestore(&rcu_lock,flags);
	while(batch){
		struct rcu_head*head=batch;
		batch=head->next;
		head->func(head);
	}
}

/* Held around sched_lock while waiting, which rcu_lock must never be. */
static spinlock rcu_done_lock=spinlock_initiator;

struct rcu_wait{
	struct rcu_head head;
	wait_queue done;
	bool completed;
};

static void rcu_complete(struct rcu_head*head){
	struct rcu_wait*wait=container_of(head,struct rcu_wait,head);
	uintn_t flags=spinlock_lock_irqsave(&rcu_done_lock);
	wait->completed=true;
	wait_queue_wake_all(&wait->done);
	spinlock_unlock_irqrestore(&rcu_done_lock,flags);
}

void synchronize_rcu(void){
	struct rcu_wait wait={.done=wait_queue_initiator("rcu-grace-period")};
	assert(sched_can_block());
	call_rcu(&wait.head,rcu_complete);
	uintn_t flags=spinlock_lock_irqsave(&rcu_done_lock);
	while(!wait.completed){
		int r=wait_queue_wait_guarded_irqsave_uninterruptible(&wait.done,&rcu_done_lock,&flags);
		assert(!r);
	}
	spinlock_unlock_irqrestore(&rcu_done_lock,flags);
}

void rcu_barrier(void){
	/* One worker runs callbacks in FIFO order, including detached batches. */
	synchronize_rcu();
}

static void rcu_init(void){
	rcu_wq=alloc_ordered_workqueue("rcu",0);
	assert(rcu_wq);
}
KERNEL_CONSTRUCTOR(rcu_init);
