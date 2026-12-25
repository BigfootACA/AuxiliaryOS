/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Work queues, as Linux has them: a function to run later in a kernel task
 * of the queue's, where it may sleep, rather than a task of its own.
 *
 *   work_struct w;  INIT_WORK(&w, fn);  queue_work(system_wq, &w);
 *   delayed_work d; INIT_DELAYED_WORK(&d, fn);  schedule_delayed_work(&d, 100);
 *
 * Queuing one that is pending already does nothing and says so; one that
 * is running is queued again, to run once more after. Queuing, and a
 * delayed one's arming, may be done from an interrupt handler, but not with
 * sched_lock held, which waking a worker takes: see sched_unlock_defer().
 *
 * Before what a work item uses goes, cancel_work_sync() or
 * cancel_delayed_work_sync() takes it off and waits for it to have run;
 * flush_work() lets it run first. Either from the work itself would wait
 * for itself, and returns at once instead. While one cancels it, the item
 * cannot be queued, as in Linux: an item that queues itself again as it
 * runs is not left armed by a cancel that waited for it.
 *
 * system_wq has a few workers, for short items; system_highpri_wq runs at
 * the highest priority. An item that blocks for long, such as a transfer
 * with no timeout, belongs on a queue of its own from alloc_workqueue().
 * An ordered queue runs one item at a time, in the order they were queued.
 * Workers stop for a handoff freeze wherever they wait. Those of a
 * WQ_FREEZE_LATE queue, which others wait on for I/O to complete, only once
 * everything else has stopped and none of them is running an item.
 */
#ifndef _KERNEL_TASK_WORKQUEUE_H
#define _KERNEL_TASK_WORKQUEUE_H
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/task/ktimer.h>

typedef struct work_struct work_struct;
typedef struct delayed_work delayed_work;
typedef struct workqueue workqueue;
typedef void(*work_func_t)(work_struct*work);

struct work_struct{
	// on its queue's list while pending, under that queue's lock
	list node;
	work_func_t func;
	// the queue it is pending on, or last ran on
	workqueue*wq;
	// queued, or a delayed one's timer armed, until it starts to run
	bool pending;
	// on wq's list, rather than waiting for its timer
	bool listed;
	// cancel_*_sync() calls under way: queuing it does nothing meanwhile
	unsigned canceling;
	// its number when last put on wq's list, what flush_workqueue() goes by
	uint64_t seq;
};

struct delayed_work{
	work_struct work;
	ktimer timer;
	// the queue it goes on once the timer fires
	workqueue*wq;
};

#define WQ_ORDERED 0x1
#define WQ_HIGHPRI 0x2
#define WQ_FREEZE_LATE 0x4

#define INIT_WORK(_w,_fn) do{\
	*(_w)=(work_struct){.func=(_fn)};\
}while(0)
#define INIT_DELAYED_WORK(_d,_fn) delayed_work_init((_d),(_fn))

// the function a delayed work item's timer runs, for DECLARE_DELAYED_WORK
extern void delayed_work_timer_fn(ktimer*timer);
// a work item, or a delayed one, defined ready to queue
#define DECLARE_WORK(_name,_fn) work_struct _name={.func=(_fn)}
#define DECLARE_DELAYED_WORK(_name,_fn) delayed_work _name={\
	.work={.func=(_fn)},\
	.timer=ktimer_initiator(delayed_work_timer_fn),\
}

#define container_of_work(_w,_type,_member) container_of((_w),_type,_member)
// the delayed_work a work function was given the work_struct of
#define to_delayed_work(_w) container_of((_w),delayed_work,work)

extern workqueue*system_wq;
extern workqueue*system_highpri_wq;

/*
 * A queue named name, with WQ_* flags, and at most max_active items running
 * at once, each in a worker of its own (0: a few; WQ_ORDERED: one). NULL
 * with errno when it cannot be made.
 */
extern workqueue*alloc_workqueue(const char*name,unsigned flags,unsigned max_active);
#define alloc_ordered_workqueue(_name,_flags) alloc_workqueue((_name),(_flags)|WQ_ORDERED,1)
// what is pending run, its workers stopped, and it gone
extern void destroy_workqueue(workqueue*wq);
// until everything queued on it by now has run
extern void flush_workqueue(workqueue*wq);

// true when queued, false when it was pending already
extern bool queue_work(workqueue*wq,work_struct*work);
static inline bool schedule_work(work_struct*work){
	return queue_work(system_wq,work);
}
// until it is neither pending nor running: whether it had to wait
extern bool flush_work(work_struct*work);
// taken off, and until it is not running: whether it was pending
extern bool cancel_work_sync(work_struct*work);
// taken off without waiting for it if running: whether it was pending
extern bool cancel_work(work_struct*work);
extern bool work_pending(const work_struct*work);

extern void delayed_work_init(delayed_work*dw,work_func_t fn);
// queued on wq once ms have passed, unless pending already: whether it was queued or armed now
extern bool queue_delayed_work(workqueue*wq,delayed_work*dw,uint64_t ms);
// as queue_delayed_work, but a pending one is moved to ms from now: whether it was pending
extern bool mod_delayed_work(workqueue*wq,delayed_work*dw,uint64_t ms);
static inline bool schedule_delayed_work(delayed_work*dw,uint64_t ms){
	return queue_delayed_work(system_wq,dw,ms);
}
// queued at once if it was waiting for its time, then until it has run
extern bool flush_delayed_work(delayed_work*dw);
// disarmed, taken off, and until it is not running: whether it was pending
extern bool cancel_delayed_work_sync(delayed_work*dw);
extern bool cancel_delayed_work(delayed_work*dw);
extern bool delayed_work_pending(const delayed_work*dw);

#ifdef CONFIG_FULL_SELFTEST
extern void work_test_set_run_hook(void(*hook)(work_struct*,bool));
#endif

#endif
