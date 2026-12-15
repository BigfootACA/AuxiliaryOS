/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TASK_SCHED_SCHED_PRIVATE_H
#define KERNEL_TASK_SCHED_SCHED_PRIVATE_H

#include"../task.h"
#include<kernel/mm/nodemask.h>
#include<kernel/core/irq.h>
#include<kernel/perf/perf.h>
#include<kernel/tty/tty.h>
#include<kernel/time/timer.h>
#include<kernel/time/clockevent.h>
#include<platform.h>
#include<irqflags.h>

#define SCHED_PRIORITY_COUNT (TASK_PRIORITY_IDLE+1)
#define SCHED_WAKE_SGI 1U
#define SCHED_MAX_CPUS (PAGE_SIZE/sizeof(void*))

typedef struct sched_cpu{
	cpu*owner;
	task*idle;
	task*prev;
	task*next;
	task*wake_target;
	/* Deadline in milliseconds for another wake to preempt this CPU. */
	uint64_t wake_protect_until;
	bool switching;
	uint64_t ticks;
	unsigned busy_seq;
	uint64_t busy_ms,busy_at;
	bool busy;
	uint64_t app_at_ms;
	uid_t app_uid;
	bool app_running;
	uintn_t lock_irq_flags;
	bool lock_held;
	bool handoff_parked;
	size_t bound_ready;
	uint64_t picks;
	uint8_t node_distance[NUMA_MAX_NODES];
	/* Runs only tasks bound to it. */
	bool exclusive;
}sched_cpu;

extern list_queue sched_ready[SCHED_PRIORITY_COUNT];
extern void sched_task_index_add_locked(task*t);
extern void sched_task_index_remove_locked(task*t);
extern uint64_t sched_ready_map;
extern size_t sched_ready_count;
extern size_t sched_unbound_ready;
extern size_t sched_idle_count;
extern uint64_t sched_idle_mask;
extern uint64_t sched_exclusive_mask;
extern bool sched_idle_dispatching;
extern bool sched_ipi_ready;
extern bool sched_notify_pending;
extern list_queue sched_timed;
extern size_t sched_timed_count;
extern uint64_t sched_next_wake;
extern size_t sched_zombie_count;
extern bool sched_enabled;
extern void sched_account_busy(sched_cpu*sc,uint64_t now,bool busy);
extern void sched_app_account_switch(sched_cpu*sc,const task*next);
extern sched_cpu sched_cpus[SCHED_MAX_CPUS];

extern sched_cpu*sched_cpu_get(cpu*c);
extern void task_child_changed(task*parent);
extern void sched_check_context(const task*t);
extern void sched_check_stack(task*t);
extern void sched_timed_publish_locked(void);
extern void sched_timed_remove_locked(task*t);
extern void sched_unlink_ready_locked(task*t);
extern task*sched_pick_locked(void);
extern task*sched_wake_target_locked(sched_cpu*sc,unsigned priority,cpu*current);
extern bool sched_wake_link_locked(task*t);
extern bool sched_wake_defer_locked(sched_cpu*sc);
extern bool sched_wake_ipi(unsigned irq,void*arg);
extern void sched_wake_expired(void);
extern void sched_reap_note_locked(task*t);
extern bool task_exec_thread_candidate(task*self,task*t);
extern bool sched_handoff_eligible_locked(task*t,cpu*c);
extern bool sched_task_eligible_locked(task*t,cpu*c);
extern bool sched_handoff_start_allowed_locked(void);
extern void sched_handoff_idle_checkpoint(void);
extern void sched_handoff_tick(void);
extern bool sched_cpu_has_ready_work(cpu*c);
extern void sched_set_cpu_binding_locked(task*t,cpu*target);

static inline uint64_t sched_runtime_now_ns(void){
	return timer_read_nanoseconds();
}

static inline uint64_t sched_runtime_ns_to_ms(uint64_t ns){
	return ns/1000000ULL;
}

static inline bool task_runtime_system_mode(const task*t){
	return t->scope==TASK_KERN||t->kernel_mode;
}

extern void sched_task_runtime_start_locked(task*t,uint64_t now_ns);
extern void sched_task_runtime_stop_locked(task*t,uint64_t now_ns);
extern uint64_t sched_task_runtime_ns_locked(const task*t,uint64_t now_ns,
	uint64_t*user_ns,uint64_t*system_ns);

#endif
