/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TASK_HANDOFF_H
#define KERNEL_TASK_HANDOFF_H

#include<kernel/task/task.h>

typedef struct sched_handoff sched_handoff;
typedef int(*sched_cpu_stop_callback)(struct cpu*current,void*context);

typedef enum sched_handoff_state{
	SCHED_HANDOFF_PREPARED,
	SCHED_HANDOFF_MIGRATING,
	SCHED_HANDOFF_DRAINING,
	SCHED_HANDOFF_FREEZING,
	SCHED_HANDOFF_FROZEN,
	SCHED_HANDOFF_COMMITTED,
	SCHED_HANDOFF_CANCELLED,
}sched_handoff_state;

typedef enum sched_handoff_blocking_reason{
	SCHED_HANDOFF_BLOCK_NONE,
	SCHED_HANDOFF_BLOCK_ON_CPU,
	SCHED_HANDOFF_BLOCK_RECLAIM,
	SCHED_HANDOFF_BLOCK_RELEASE,
	SCHED_HANDOFF_BLOCK_UNFROZEN,
}sched_handoff_blocking_reason;

typedef struct sched_handoff_info{
	sched_handoff_state state;
	pid_t owner;
	size_t participants;
	size_t frozen;
	size_t secondary_cpus;
	size_t parked_cpus;
	int error;
	pid_t blocking_task;
	sched_handoff_blocking_reason blocking_reason;
}sched_handoff_info;

/* -1 releases a binding. CPU indices refer to the permanent CPU registry. */
extern int task_bind_cpu(task*t,int index);
/* An exclusive CPU runs only the tasks bound to it. */
extern int sched_cpu_set_exclusive(int index,bool exclusive);
extern int task_get_cpu_binding(task*t,int*index);
/* Same ownership rules as task_join. The caller must hold no other locks. */
extern int task_join_handoff(task*t,int*code);

/* Allocation and the owner reference are prepared before map capture.
 * Begin/freezing/cancellation allocate nothing. The owner executes these
 * operations; destruction is serialized with every caller and query. */
extern sched_handoff*sched_handoff_prepare(void);
extern int sched_handoff_begin(sched_handoff*handoff,uint64_t timeout_ms);
extern int sched_handoff_request_freeze(sched_handoff*handoff);
extern int sched_handoff_freeze(sched_handoff*handoff,uint64_t timeout_ms);
/* Predicate must not sleep or acquire locks; it runs under sched_lock. */
extern int sched_handoff_freeze_until(sched_handoff*handoff,uint64_t deadline,bool(*cancelled)(void*),void*arg);
extern int sched_handoff_cancel(sched_handoff*handoff);
extern int sched_handoff_destroy(sched_handoff*handoff);
extern int sched_handoff_query(sched_handoff*handoff,sched_handoff_info*info);
/* Irreversible scheduler stop; the caller must already have prepared device
 * drain, CPU_OFF and the architecture backend. Commit requires a frozen BSP. */
extern int sched_handoff_commit(sched_handoff*handoff);
extern int sched_handoff_set_cpu_stop(sched_handoff*handoff,sched_cpu_stop_callback stop,void*context);
extern int sched_handoff_stop_cpus(sched_handoff*handoff);

/* Explicit lock-free boundaries only. It may sleep and preserves the current
 * exception/continuation stack. Interrupt handlers must never call this. */
extern void sched_handoff_checkpoint(void);
/* A handoff is under way. Long loops that only park between rounds stop early. */
extern bool sched_handoff_pending(void);
extern void sched_handoff_task_exit(task*t);
/* The caller holds only guard, or no lock when guard is NULL. IRQ-save callers
 * pass their flags pointer. Wake/freeze registration is atomic under sched_lock;
 * the guard is dropped before acknowledging freeze and reacquired on return. */
extern int sched_handoff_wait(wait_queue*wq,spinlock*guard,uintn_t*flags,uint64_t timeout_ms);
/* As sched_handoff_wait(), but pending signals do not end the wait. */
extern int sched_handoff_wait_uninterruptible(
	wait_queue*wq,spinlock*guard,uintn_t*flags,uint64_t timeout_ms
);
/* Only fatal signals interrupt this wait. ready runs under sched_lock. */
extern int sched_handoff_wait_until(wait_queue*wq,bool(*ready)(void*),void*priv);

#endif
