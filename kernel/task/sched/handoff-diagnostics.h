/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TASK_SCHED_HANDOFF_DIAGNOSTICS_H
#define KERNEL_TASK_SCHED_HANDOFF_DIAGNOSTICS_H

#include<kernel/task/handoff.h>

#define SCHED_HANDOFF_DIAGNOSTIC_FRAMES 12U
typedef struct sched_handoff_failure{
	uint64_t sequence;
	uint64_t time_ms;
	pid_t owner;
	pid_t blocking;
	sched_handoff_blocking_reason reason;
	task_state state;
	enum task_queue_kind queue;
	bool on_cpu;
	bool waitable;
	bool timed;
	uint64_t wake_at;
	char waiting[32];
	unsigned frame_count;
	uintn_t frames[SCHED_HANDOFF_DIAGNOSTIC_FRAMES];
}sched_handoff_failure;

extern sched_handoff_failure sched_handoff_last_failure;
/* Capture a bounded off-CPU stack before cancellation changes wait state.
 * The caller holds sched_lock; this neither allocates nor emits a log. */
extern void sched_handoff_capture_failure_locked(sched_handoff*handoff);

#endif
