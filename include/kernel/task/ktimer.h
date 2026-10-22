/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Kernel timers: a function called once a monotonic deadline passes, in a
 * kernel task of their own, so it may take locks and wake wait queues as
 * any task code does. Resolution is the scheduler's, a millisecond.
 */
#ifndef _KERNEL_TASK_KTIMER_H
#define _KERNEL_TASK_KTIMER_H
#include<stdint.h>
#include<stdbool.h>
#include<list.h>

typedef struct ktimer ktimer;
typedef void(*ktimer_fn)(ktimer*timer);

struct ktimer{
	// under the timer lock
	list node;
	bool armed;
	// timer_read_milliseconds() at or after which fn runs
	uint64_t due;
	ktimer_fn fn;
};

#define ktimer_initiator(_fn) (ktimer){.fn=(_fn)}

/*
 * kernel/task/ktimer.c: run fn once due has passed, instead of when it was
 * armed for. It may be called from an interrupt handler.
 */
extern void ktimer_arm(ktimer*timer,uint64_t due);
/*
 * Take it off without waiting for a function already running: whether it
 * was armed. It may be called from an interrupt handler.
 */
extern bool ktimer_disarm(ktimer*timer);
/*
 * Disarm it, and return once its function is not running any more: after
 * this the timer and what its function uses may go. Its own function may
 * cancel it, which then does not wait for itself.
 */
extern void ktimer_cancel(ktimer*timer);

#endif
