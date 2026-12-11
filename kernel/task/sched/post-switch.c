/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"sched-private.h"
#include<kernel/core/trace.h>
#include<kernel/soc/cpufreq.h>

void sched_post_switch(void*cookie){
	cpu*c;
	sched_cpu*sc=cookie;
	task*prev,*next;
	bool zombie,woken=false;
	uintn_t incoming_irq_flags;
	uint64_t now,started,elapsed;
	PANIC_IF(!sc||!(c=sc->owner),"scheduler switch has no CPU owner");
	next=sc->next;
	prev=sc->prev;
	PANIC_IF(
		!sc->switching||!prev||!next,
		"CPU %"FMT_UN" completed an invalid scheduler switch",c->index
	);
	PANIC_IF(next->oncpu!=c,"incoming task %"FMT_64" lost CPU %"FMT_UN,(int64_t)next->pid,c->index);
	now=timer_is_initialized()?timer_read_milliseconds():0;
	sched_account_busy(sc,now,!next->is_idle);
	started=__atomic_load_n(&prev->run_started_ms,__ATOMIC_RELAXED);
	if(started&&now>=started){
		elapsed=now-started;
		__atomic_add_fetch(&prev->runtime_ms,elapsed,__ATOMIC_RELAXED);
		if(prev->scope==TASK_KERN||prev->kernel_mode)
			__atomic_add_fetch(&prev->system_runtime_ms,elapsed,__ATOMIC_RELAXED);
		else
			__atomic_add_fetch(&prev->user_runtime_ms,elapsed,__ATOMIC_RELAXED);
	}
	__atomic_store_n(&next->run_started_ms,now,__ATOMIC_RELAXED);
	__atomic_store_n(&c->task,next,__ATOMIC_RELEASE);
	if(unlikely(system_trace_enabled()))
		system_trace_switch(c->index,prev->is_idle?0:prev->pid,next->is_idle?0:next->pid);
	arch_task_switch_user_tls(next);
	perf_task_sched_in(next);
	sc->next=NULL;
	sched_check_context(prev);
	incoming_irq_flags=arch_task_irq_flags(&next->ctx);
	sc->prev=NULL;
	sched_lock_acquire();
	sched_app_account_switch(sc,next);
	zombie=prev->state==TASK_ZOMBIE;
	mem_barrier();
	prev->oncpu=NULL;
	mem_barrier();
	if(
		!prev->is_idle&&
		(prev->state==TASK_RUNNING||
		(prev->state==TASK_READY&&prev->queue_kind==TASK_QUEUE_NONE))
	)sched_enqueue_locked(prev);
	if(zombie){
		sched_reap_note_locked(prev);
		prev->vfork_exec_done=true;
		woken|=wait_queue_wake_all_locked(&prev->vfork)>0;
		woken|=wait_queue_wake_all_locked(&prev->exited)>0;
	}
	sc->switching=false;
	sched_lock_release();
	if(woken||__atomic_load_n(&sched_ready_count,__ATOMIC_ACQUIRE)>0)
		sched_notify();
	c->atomic_depth=next->atomic_depth;
	c->spinlock_depth=next->spinlock_depth;
	c->irq_save_depth=next->irq_save_depth;
	if(next->is_idle)cpufreq_sched_idle(c);
	else cpufreq_sched_update(c);
	irq_restore(incoming_irq_flags);
}
