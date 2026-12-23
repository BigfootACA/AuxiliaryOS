/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TASK_SCHED_HANDOFF_PRIVATE_H
#define KERNEL_TASK_SCHED_HANDOFF_PRIVATE_H

#include"sched-private.h"
#include<kernel/task/handoff.h>
#include"handoff-diagnostics.h"

struct sched_handoff{
	sched_handoff_state state;
	task*owner;
	cpu*bsp;
	cpu*previous_binding;
	wait_queue frozen_wait;
	int error;
	sched_cpu_stop_callback cpu_stop;
	void*cpu_stop_context;
	bool stop_requested;
	/* Everything else is frozen and the late workers are idle: they freeze too. */
	bool late_released;
	pid_t blocking_task;
	sched_handoff_blocking_reason blocking_reason;
};

/* Every token/participant field is protected by sched_lock. */
extern sched_handoff*sched_active_handoff;
extern bool sched_handoff_active;
extern uint64_t sched_handoff_migration_deadline;
/* Global lifetime-independent wake generation; written under sched_lock. */
extern uint64_t sched_handoff_generation;
extern void sched_handoff_cancel_locked(sched_handoff*handoff,int error);
extern bool sched_handoff_tasks_ready_locked(sched_handoff*handoff);
extern bool sched_handoff_cpus_ready_locked(sched_handoff*handoff);
extern bool sched_handoff_requested_locked(task*t);
/* A late worker with no item in hand, which freezes once everything else has. */
extern bool sched_handoff_late_idle_locked(const sched_handoff*handoff,const task*t);

#endif
