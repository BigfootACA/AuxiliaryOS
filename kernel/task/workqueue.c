/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Work queues, see <kernel/task/workqueue.h>
 *
 * One lock, taken with IRQs masked, keeps every queue's list and every
 * item's state, so that an item moves between its timer, a list and a
 * worker in one place. A worker takes the first item on its queue's list
 * that no other worker of the queue is running, which keeps an item from
 * running twice at once, and an ordered queue has a single worker. Each
 * queue counts what has gone onto its list and what has come off it, run
 * or taken off, which is what flushing it waits on.
 */
#define TAG "workqueue"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/core/spinlock.h>
#include<kernel/time/timer.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/task/workqueue.h>
#include<stdio.h>

// workers a queue has at most, and when not said
#define WQ_MAX_WORKERS 16
#define WQ_DEFAULT_WORKERS 4

struct workqueue{
	char name[24];
	unsigned flags;
	list_queue items;
	// a worker waits on more for items; a flusher on done for one to have run
	wait_queue more;
	wait_queue done;
	unsigned nworkers;
	task*workers[WQ_MAX_WORKERS];
	work_struct*running[WQ_MAX_WORKERS];
	// the number each running one had on the list
	uint64_t running_seq[WQ_MAX_WORKERS];
	// how many have been put on the list, each numbered so
	uint64_t queued;
	bool dying;
};

static spinlock work_lock=spinlock_initiator;

#ifdef CONFIG_FULL_SELFTEST
static void(*work_test_run_hook)(work_struct*,bool);

void work_test_set_run_hook(void(*hook)(work_struct*,bool)){
	__atomic_store_n(&work_test_run_hook,hook,__ATOMIC_RELEASE);
}
#endif

static workqueue system_wq_storage={
	.name="events",
	.items=list_queue_initiator,
	.more=wait_queue_initiator("events"),
	.done=wait_queue_initiator("events-done"),
};
static workqueue system_highpri_wq_storage={
	.name="events_highpri",
	.flags=WQ_HIGHPRI,
	.items=list_queue_initiator,
	.more=wait_queue_initiator("events_highpri"),
	.done=wait_queue_initiator("events_highpri-done"),
};
workqueue*system_wq=&system_wq_storage;
workqueue*system_highpri_wq=&system_highpri_wq_storage;

// on wq's list, wq pending already, work_lock held
static void list_locked(workqueue*wq,work_struct*work){
	work->wq=wq;
	work->listed=true;
	work->seq=++wq->queued;
	list_queue_push(&wq->items,&work->node);
}

// off its list, work_lock held, one that has to be listed
static void unlist_locked(work_struct*work){
	list_queue_remove(&work->wq->items,&work->node);
	work->listed=false;
}

// the worker slot of wq the current task is, -1 for none, work_lock held
static int self_slot_locked(workqueue*wq){
	task*cur=task_current();
	for(unsigned i=0;wq&&cur&&i<wq->nworkers;i++)if(wq->workers[i]==cur)return (int)i;
	return -1;
}

static bool running_locked(const work_struct*work){
	workqueue*wq=work->wq;
	for(unsigned i=0;wq&&i<wq->nworkers;i++)if(wq->running[i]==work)return true;
	return false;
}

// whether the current task is running work itself, work_lock held
static bool self_running_locked(const work_struct*work){
	int slot=self_slot_locked(work->wq);
	return slot>=0&&work->wq->running[slot]==work;
}

bool queue_work(workqueue*wq,work_struct*work){
	uintn_t flags;
	if(unlikely(!wq||!work||!work->func))return false;
	flags=spinlock_lock_irqsave(&work_lock);
	if(work->pending||work->canceling){
		spinlock_unlock_irqrestore(&work_lock,flags);
		return false;
	}
	work->pending=true;
	list_locked(wq,work);
	spinlock_unlock_irqrestore(&work_lock,flags);
	(void)wait_queue_wake_one(&wq->more);
	return true;
}

bool work_pending(const work_struct*work){
	return work&&__atomic_load_n(&work->pending,__ATOMIC_ACQUIRE);
}

/*
 * Until work is neither pending nor running, work_lock held across, as
 * flags says: false when it is the current task's own, which would wait
 * for itself. A line logged can queue the log's own work, so it is let go
 * around that.
 */
static bool wait_idle_locked(work_struct*work,uintn_t*flags){
	bool waited=false;
	if(self_running_locked(work)){
		workqueue*wq=work->wq;
		spinlock_unlock_irqrestore(&work_lock,*flags);
		log_warn("%s waits for itself to run, and is not waited for",wq->name);
		*flags=spinlock_lock_irqsave(&work_lock);
		return false;
	}
	while(work->wq&&(work->listed||running_locked(work))){
		waited=true;
		(void)sched_handoff_wait_uninterruptible(
			&work->wq->done,&work_lock,flags,0
		);
	}
	return waited;
}

bool flush_work(work_struct*work){
	uintn_t flags;
	bool waited;
	if(unlikely(!work))return false;
	flags=spinlock_lock_irqsave(&work_lock);
	waited=wait_idle_locked(work,&flags);
	spinlock_unlock_irqrestore(&work_lock,flags);
	return waited;
}

// taken off its list, and not pending: whether it was, work_lock held
static bool take_off_locked(work_struct*work){
	bool was=work->pending;
	if(work->listed)unlist_locked(work);
	work->pending=false;
	// whoever flushes the queue or the item waits for it no more
	if(was&&work->wq)(void)wait_queue_wake_all(&work->wq->done);
	return was;
}

bool cancel_work(work_struct*work){
	uintn_t flags;
	bool was;
	if(unlikely(!work))return false;
	flags=spinlock_lock_irqsave(&work_lock);
	was=take_off_locked(work);
	spinlock_unlock_irqrestore(&work_lock,flags);
	return was;
}

bool cancel_work_sync(work_struct*work){
	uintn_t flags;
	bool was;
	if(unlikely(!work))return false;
	flags=spinlock_lock_irqsave(&work_lock);
	work->canceling++;
	was=take_off_locked(work);
	(void)wait_idle_locked(work,&flags);
	work->canceling--;
	spinlock_unlock_irqrestore(&work_lock,flags);
	return was;
}

/* ---------------------------------------------------------------- delayed */

void delayed_work_timer_fn(ktimer*timer){
	delayed_work*dw=container_of(timer,delayed_work,timer);
	uintn_t flags=spinlock_lock_irqsave(&work_lock);
	/*
	 * Still waiting for its time: nobody cancelled or flushed it meanwhile,
	 * nor moved it on with mod_delayed_work while this waited for the lock,
	 * which armed the timer again under it.
	 */
	workqueue*wq=dw->wq;
	bool due=dw->work.pending&&!dw->work.listed&&wq&&!__atomic_load_n(&dw->timer.armed,__ATOMIC_ACQUIRE);
	if(due)list_locked(wq,&dw->work);
	spinlock_unlock_irqrestore(&work_lock,flags);
	// wq, not dw, which may be freed by its own run once the lock is let go
	if(due)(void)wait_queue_wake_one(&wq->more);
}

void delayed_work_init(delayed_work*dw,work_func_t fn){
	*dw=(delayed_work){
		.work={.func=fn},
		.timer=ktimer_initiator(delayed_work_timer_fn),
	};
}

// pending on wq, listed at once for no delay or armed for it, work_lock held
static void delay_locked(workqueue*wq,delayed_work*dw,uint64_t ms){
	dw->wq=wq;
	dw->work.wq=wq;
	dw->work.pending=true;
	if(!ms)list_locked(wq,&dw->work);
	else ktimer_arm(&dw->timer,timer_read_milliseconds()+ms);
}

bool queue_delayed_work(workqueue*wq,delayed_work*dw,uint64_t ms){
	uintn_t flags;
	if(unlikely(!wq||!dw||!dw->work.func))return false;
	flags=spinlock_lock_irqsave(&work_lock);
	if(dw->work.pending||dw->work.canceling){
		spinlock_unlock_irqrestore(&work_lock,flags);
		return false;
	}
	delay_locked(wq,dw,ms);
	spinlock_unlock_irqrestore(&work_lock,flags);
	if(!ms)(void)wait_queue_wake_one(&wq->more);
	return true;
}

bool mod_delayed_work(workqueue*wq,delayed_work*dw,uint64_t ms){
	uintn_t flags;
	bool was;
	if(unlikely(!wq||!dw||!dw->work.func))return false;
	flags=spinlock_lock_irqsave(&work_lock);
	// as Linux's does, nothing while it is being cancelled
	if(dw->work.canceling){
		spinlock_unlock_irqrestore(&work_lock,flags);
		return false;
	}
	was=dw->work.pending;
	(void)ktimer_disarm(&dw->timer);
	if(dw->work.listed)unlist_locked(&dw->work);
	delay_locked(wq,dw,ms);
	spinlock_unlock_irqrestore(&work_lock,flags);
	if(!ms)(void)wait_queue_wake_one(&wq->more);
	return was;
}

bool delayed_work_pending(const delayed_work*dw){
	return dw&&work_pending(&dw->work);
}

bool flush_delayed_work(delayed_work*dw){
	uintn_t flags;
	bool waited;
	if(unlikely(!dw))return false;
	flags=spinlock_lock_irqsave(&work_lock);
	// its time is now
	if(dw->work.pending&&!dw->work.listed&&dw->wq){
		(void)ktimer_disarm(&dw->timer);
		list_locked(dw->wq,&dw->work);
		(void)wait_queue_wake_one(&dw->wq->more);
	}
	waited=wait_idle_locked(&dw->work,&flags);
	spinlock_unlock_irqrestore(&work_lock,flags);
	return waited;
}

bool cancel_delayed_work(delayed_work*dw){
	uintn_t flags;
	bool was;
	if(unlikely(!dw))return false;
	flags=spinlock_lock_irqsave(&work_lock);
	(void)ktimer_disarm(&dw->timer);
	was=take_off_locked(&dw->work);
	spinlock_unlock_irqrestore(&work_lock,flags);
	return was;
}

bool cancel_delayed_work_sync(delayed_work*dw){
	uintn_t flags;
	bool was;
	if(unlikely(!dw))return false;
	flags=spinlock_lock_irqsave(&work_lock);
	dw->work.canceling++;
	(void)ktimer_disarm(&dw->timer);
	was=take_off_locked(&dw->work);
	spinlock_unlock_irqrestore(&work_lock,flags);
	// a timer function that was running has found it not pending, and listed nothing
	ktimer_cancel(&dw->timer);
	flags=spinlock_lock_irqsave(&work_lock);
	(void)wait_idle_locked(&dw->work,&flags);
	dw->work.canceling--;
	spinlock_unlock_irqrestore(&work_lock,flags);
	return was;
}

/* ---------------------------------------------------------------- workers */

typedef struct worker_slot{
	workqueue*wq;
	unsigned index;
}worker_slot;

// the first item on the list no other worker of wq runs, taken off it, work_lock held
static work_struct*next_locked(workqueue*wq){
	for(list*l=wq->items.head;l;l=list_next(l)){
		work_struct*work=container_of(l,work_struct,node);
		if(running_locked(work))continue;
		list_queue_remove(&wq->items,&work->node);
		work->listed=false;
		return work;
	}
	return NULL;
}

static int worker_main(void*arg){
	worker_slot slot=*(worker_slot*)arg;
	workqueue*wq=slot.wq;
	uintn_t flags;
	free(arg);
	flags=spinlock_lock_irqsave(&work_lock);
	for(;;){
		work_struct*work=next_locked(wq);
		if(!work){
			if(wq->dying)break;
			(void)sched_handoff_wait(&wq->more,&work_lock,&flags,0);
			continue;
		}
		// queued again while it runs, it runs once more after
		work->pending=false;
		wq->running[slot.index]=work;
		wq->running_seq[slot.index]=work->seq;
		spinlock_unlock_irqrestore(&work_lock,flags);
		__atomic_store_n(&task_current()->handoff_busy,true,__ATOMIC_RELEASE);
#ifdef CONFIG_FULL_SELFTEST
		if(unlikely(work_test_run_hook))work_test_run_hook(work,true);
#endif
		work->func(work);
#ifdef CONFIG_FULL_SELFTEST
		if(unlikely(work_test_run_hook))work_test_run_hook(work,false);
#endif
		__atomic_store_n(&task_current()->handoff_busy,false,__ATOMIC_RELEASE);
		sched_handoff_checkpoint();
		flags=spinlock_lock_irqsave(&work_lock);
		wq->running[slot.index]=NULL;
		(void)wait_queue_wake_all(&wq->done);
		// another worker may have passed over it while this one ran it
		if(wq->items.head)(void)wait_queue_wake_one(&wq->more);
	}
	spinlock_unlock_irqrestore(&work_lock,flags);
	return 0;
}

// count workers started for wq: 0 or an errno, with those started running
static int workers_start(workqueue*wq,unsigned count){
	int priority=(wq->flags&WQ_HIGHPRI)?TASK_PRIORITY_HIGHEST:TASK_PRIORITY_DEFAULT;
	for(unsigned i=0;i<count;i++){
		worker_slot*slot=malloc(sizeof(*slot));
		char name[32];
		task*t;
		int r;
		if(!slot)return ENOMEM;
		*slot=(worker_slot){wq,i};
		snprintf(name,sizeof(name),"kworker/%s:%u",wq->name,i);
		if(!(t=task_create_kernel_ex(name,worker_main,slot,priority,false))){
			free(slot);
			return errno?:ENOMEM;
		}
		t->handoff_late=(wq->flags&WQ_FREEZE_LATE)!=0;
		{
			uintn_t flags=spinlock_lock_irqsave(&work_lock);
			wq->workers[i]=t;
			wq->nworkers=i+1;
			spinlock_unlock_irqrestore(&work_lock,flags);
		}
		if((r=task_start(t))){
			uintn_t flags=spinlock_lock_irqsave(&work_lock);
			wq->workers[i]=NULL;
			wq->nworkers=i;
			spinlock_unlock_irqrestore(&work_lock,flags);
			task_free(t);
			free(slot);
			return r;
		}
	}
	return 0;
}

static void workers_stop(workqueue*wq){
	uintn_t flags=spinlock_lock_irqsave(&work_lock);
	unsigned n=wq->nworkers;
	wq->dying=true;
	spinlock_unlock_irqrestore(&work_lock,flags);
	(void)wait_queue_wake_all(&wq->more);
	for(unsigned i=0;i<n;i++)if(wq->workers[i])(void)task_join(wq->workers[i],NULL);
}

workqueue*alloc_workqueue(const char*name,unsigned flags,unsigned max_active){
	workqueue*wq;
	unsigned count=(flags&WQ_ORDERED)?1:max_active?MIN(max_active,(unsigned)WQ_MAX_WORKERS):WQ_DEFAULT_WORKERS;
	int r;
	if(!(wq=calloc(1,sizeof(*wq))))return NULL;
	snprintf(wq->name,sizeof(wq->name),"%s",name?:"wq");
	wq->flags=flags;
	wq->items=list_queue_initiator;
	wq->more=wait_queue_initiator("workqueue");
	wq->done=wait_queue_initiator("workqueue-done");
	if((r=workers_start(wq,count))){
		workers_stop(wq);
		free(wq);
		errno=r;
		return NULL;
	}
	return wq;
}

// one put on wq's list by the target-th time is still listed or running, work_lock held
static bool flush_busy_locked(workqueue*wq,uint64_t target){
	for(list*l=wq->items.head;l;l=list_next(l))
		if(container_of(l,work_struct,node)->seq<=target)return true;
	for(unsigned i=0;i<wq->nworkers;i++)if(wq->running[i]&&wq->running_seq[i]<=target)return true;
	return false;
}

/*
 * What was on the list or running when it was called, by the numbers they
 * were listed with: one queued after, or run first by another worker, is
 * not what it waits for, nor what lets it go early.
 */
void flush_workqueue(workqueue*wq){
	uintn_t flags;
	uint64_t target;
	if(unlikely(!wq))return;
	flags=spinlock_lock_irqsave(&work_lock);
	if(self_slot_locked(wq)>=0){
		spinlock_unlock_irqrestore(&work_lock,flags);
		log_warn("%s flushed by its own worker, which would wait for itself",wq->name);
		return;
	}
	target=wq->queued;
	while(flush_busy_locked(wq,target))(void)sched_handoff_wait_uninterruptible(
		&wq->done,&work_lock,&flags,0
	);
	spinlock_unlock_irqrestore(&work_lock,flags);
}

void destroy_workqueue(workqueue*wq){
	if(unlikely(!wq||wq==system_wq||wq==system_highpri_wq))return;
	flush_workqueue(wq);
	workers_stop(wq);
	free(wq);
}

static void system_workqueues_init(void){
	int r;
	if((r=workers_start(system_wq,WQ_DEFAULT_WORKERS)))
		log_error("cannot start the workers of %s: %s",system_wq->name,strerror(r));
	if((r=workers_start(system_highpri_wq,2)))
		log_error("cannot start the workers of %s: %s",system_highpri_wq->name,strerror(r));
}
KERNEL_CONSTRUCTOR(system_workqueues_init);
