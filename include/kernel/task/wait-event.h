/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Waiting for a condition on a wait queue, as Linux's wait_event does
 *
 *   wait_event(wq, condition)
 *   wait_event_timeout(wq, condition, ms)
 *   wait_event_uninterruptible(wq, condition)
 *   wait_event_uninterruptible_timeout(wq, condition, ms)
 *
 * The task goes on the queue first and looks at the condition after, so a
 * wake up from whoever makes it true cannot fall between the look and the
 * sleep, which is how a worker that checks, then sleeps loses one. The
 * condition is evaluated again after every wake up, and must be safe to
 * evaluate with no lock held; whoever makes it true wakes wq after.
 *
 * Unlike Linux's, they return an errno: 0 once the condition holds,
 * ETIMEDOUT when ms passed first (0 waits for ever), EINTR when a signal is
 * pending (a kernel task has none), or what preparing to sleep failed with.
 * A freeze for a handoff is honoured while waiting, as everywhere a
 * prepared wait sleeps.
 *
 * kthread_should_stop() in the condition lets kthread_stop() end the wait.
 */
#ifndef _KERNEL_TASK_WAIT_EVENT_H
#define _KERNEL_TASK_WAIT_EVENT_H
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>

#define wait_event_timeout(wq,condition,ms) ({\
	wait_queue*__we_queue=(wq);\
	uint64_t __we_ms=(ms),__we_end=__we_ms?timer_read_milliseconds()+__we_ms:0;\
	int __we_r=0;\
	for(;;){\
		wait_queue_entry __we_entry;\
		uint64_t __we_left=0;\
		if(condition)break;\
		if(__we_end){\
			uint64_t __we_now=timer_read_milliseconds();\
			if(__we_now>=__we_end){\
				__we_r=ETIMEDOUT;\
				break;\
			}\
			__we_left=__we_end-__we_now;\
		}\
		if((__we_r=wait_queue_prepare_many(&__we_entry,&__we_queue,1,__we_left,__we_end!=0)))break;\
		if(condition){\
			wait_queue_cancel_prepared();\
			break;\
		}\
		if((__we_r=wait_queue_sleep_prepared()))break;\
	}\
	__we_r;\
})

#define wait_event(wq,condition) wait_event_timeout(wq,condition,0)

/*
 * The same, deaf to signals, for a wait that must not end before its
 * condition does: whoever makes it true still uses what the caller frees next.
 */
#define wait_event_uninterruptible_timeout(wq,condition,ms) ({\
	wait_queue*__we_queue=(wq);\
	uint64_t __we_ms=(ms),__we_end=__we_ms?timer_read_milliseconds()+__we_ms:0;\
	int __we_r=0;\
	for(;;){\
		wait_queue_entry __we_entry;\
		uint64_t __we_left=0;\
		if(condition)break;\
		if(__we_end){\
			uint64_t __we_now=timer_read_milliseconds();\
			if(__we_now>=__we_end){\
				__we_r=ETIMEDOUT;\
				break;\
			}\
			__we_left=__we_end-__we_now;\
		}\
		if((__we_r=wait_queue_prepare_uninterruptible(&__we_entry,__we_queue,__we_left,__we_end!=0)))break;\
		if(condition){\
			wait_queue_cancel_prepared();\
			break;\
		}\
		(void)wait_queue_sleep_prepared();\
	}\
	__we_r;\
})

#define wait_event_uninterruptible(wq,condition) wait_event_uninterruptible_timeout(wq,condition,0)

/*
 * A kernel task's own stop request, as Linux's kthread has: whether
 * kthread_stop() asked the current task to end.
 */
extern bool kthread_should_stop(void);
/*
 * Ask t to end, wake it, and wait until it has: its exit code, or a
 * negative errno when it cannot be joined. t must not be detached, and
 * must look at kthread_should_stop() wherever it waits.
 */
extern int kthread_stop(task*t);

#endif
