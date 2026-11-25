/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Scheduler internal interface, not exported outside kernel/task
 *
 */

#ifndef _KERNEL_TASK_INTERNAL_H
#define _KERNEL_TASK_INTERNAL_H
#define TAG "task"
#include<assert.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<errno.h>
#include<stdio.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/time/timer.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/context.h>
#include<kernel/task/task.h>
#include<kernel/mm/memory.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/fd.h>
#include<kernel/mm/vma.h>
// after vma.h: signal_setup_mm is declared only once mm_struct exists
#include<kernel/task/signal.h>
#include<kernel/soc/cpu.h>

/*
 * of_node is 24 bytes with or without HAVE_fdt (the fallback is char[24] and
 * both are checked by static_assert), so struct cpu has the same layout here
 * as it has in the cpu driver without pulling libfdt in.
 */

/*
 * Called by arch_task_switch() with its per-CPU transaction cookie on the new
 * stack before it returns to the incoming task. It requeues (or abandons) the
 * task we switched away from.
 * This can only run once the incoming task owns the cpu, otherwise another
 * cpu could pick the outgoing task up while its registers are still live.
 */
extern void sched_post_switch(void*cookie);
extern void sched_app_account_uid_changed(task*t);

// Put a runnable task on the run queue, sched_lock must be held.
extern void sched_enqueue_locked(task*t);

/*
 * Queue a woken task FIFO and select it for the next switch when it can run
 * on the current cpu, sched_lock must be held.
 */
extern void sched_enqueue_wake_locked(task*t);

// Take a task off the run queue, sched_lock must be held.
extern void sched_dequeue_locked(task*t);

/*
 * Register t on a wait queue as a sleeper, sched_lock must be held. Doing
 * this under the same lock hold that observes the condition is what makes a
 * wait race free.
 */
extern void wait_queue_add_locked(wait_queue*wq,task*t);

/* Multi-queue wait primitives; sched_lock must be held. */
extern void wait_queue_add_entry_locked(
	wait_queue*wq,wait_queue_entry*entry,task*t
);
extern void wait_queue_remove_task_locked(task*t);

// Wake every waiter while sched_lock is already held.
extern int wait_queue_wake_all_locked(wait_queue*wq);

// Add a task to the deadline queue, sched_lock must be held.
extern void sched_timed_add_locked(task*t);

// Wake idle CPUs after publishing runnable work.
extern void sched_notify(void);

// The scheduler lock, protects the run queue, the task list and task states.
extern spinlock sched_lock;

// Global list of every live task, linked through task.all.
extern list*sched_tasks;

// Allocate a per-cpu Linux-style idle task with pid 0.
extern task*task_new_idle(void);

#endif
