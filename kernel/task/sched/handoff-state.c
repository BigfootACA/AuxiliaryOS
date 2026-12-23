/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"handoff-private.h"

bool sched_handoff_requested_locked(task*t){
	sched_handoff*handoff=sched_active_handoff;
	return handoff&&t!=handoff->owner&&handoff->state>=SCHED_HANDOFF_FREEZING&&(!t->handoff_late||handoff->late_released);
}

bool sched_handoff_late_idle_locked(const sched_handoff*handoff,const task*t){
	return t->handoff_late&&!handoff->late_released&&!t->handoff_busy&&t->handoff_waitable&&
		(t->state==TASK_SLEEP||t->state==TASK_UNINTERRUPT);
}

/* Only late workers are left and none has an item in hand: wake them to freeze. */
static void release_late_locked(sched_handoff*handoff){
	handoff->late_released=true;
	list*l;
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t==handoff->owner||!t->handoff_late||!t->handoff_waitable)continue;
		if(t->state!=TASK_SLEEP&&t->state!=TASK_UNINTERRUPT)continue;
		wait_queue_remove_task_locked(t);
		sched_enqueue_locked(t);
	}while((l=list_next(l)));
}

bool sched_handoff_tasks_ready_locked(sched_handoff*handoff){
	handoff->blocking_task=0;
	handoff->blocking_reason=SCHED_HANDOFF_BLOCK_NONE;
	bool late=false;
	pid_t late_busy=0;
	list*l;
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t==handoff->owner||t->is_idle)continue;
		sched_handoff_blocking_reason reason=SCHED_HANDOFF_BLOCK_NONE;
		if(t->oncpu)reason=SCHED_HANDOFF_BLOCK_ON_CPU;
		else if(t->mm_reclaiming)reason=SCHED_HANDOFF_BLOCK_RECLAIM;
		else if(t->mm_releasing)reason=SCHED_HANDOFF_BLOCK_RELEASE;
		if(reason!=SCHED_HANDOFF_BLOCK_NONE){
			handoff->blocking_task=t->pid;
			handoff->blocking_reason=reason;
			return false;
		}
		if(t->state==TASK_ZOMBIE||t->state==TASK_DEAD)continue;
		/* Job control stopped this task at the signal-return boundary. Its
		 * saved context is already off CPU; keep the stop across rollback. */
		if(t->state==TASK_STOPPED&&t->queue_kind==TASK_QUEUE_NONE&&list_queue_empty(&t->wait_entries))t->handoff_frozen=true;
		if(t->handoff_late&&!handoff->late_released){
			late=true;
			if(!sched_handoff_late_idle_locked(handoff,t))late_busy=t->pid;
			continue;
		}
		if(!t->handoff_frozen){
			handoff->blocking_task=t->pid;
			handoff->blocking_reason=SCHED_HANDOFF_BLOCK_UNFROZEN;
			return false;
		}
	}while((l=list_next(l)));
	if(!late)return true;
	handoff->blocking_task=late_busy;
	handoff->blocking_reason=SCHED_HANDOFF_BLOCK_UNFROZEN;
	if(!late_busy)release_late_locked(handoff);
	return false;
}

bool sched_handoff_cpus_ready_locked(sched_handoff*handoff){
	for(size_t i=0;i<SCHED_MAX_CPUS;i++){
		cpu*c=cpus_virt_map[i];
		if(!c||c==handoff->bsp||c->status!=CPU_RUNNING)continue;
		sched_cpu*sc=&sched_cpus[i];
		if(!sc->handoff_parked||sc->switching||c->task!=sc->idle)return false;
	}
	return true;
}

int sched_handoff_query(sched_handoff*handoff,sched_handoff_info*info){
	if(!handoff||!info)return EINVAL;
	sched_lock_acquire();
	*info=(sched_handoff_info){
		.state=handoff->state,
		.owner=handoff->owner->pid,
		.error=handoff->error,
		.blocking_task=handoff->blocking_task,
		.blocking_reason=handoff->blocking_reason,
	};
	bool active=sched_active_handoff==handoff;
	list*l;
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t==handoff->owner||t->is_idle||t->state==TASK_ZOMBIE||t->state==TASK_DEAD)continue;
		info->participants++;
		if(active&&t->handoff_frozen&&!t->oncpu)info->frozen++;
	}while((l=list_next(l)));
	for(size_t i=0;i<SCHED_MAX_CPUS;i++){
		cpu*c=cpus_virt_map[i];
		if(!c||c==handoff->bsp||c->status!=CPU_RUNNING)continue;
		info->secondary_cpus++;
		if(active&&sched_cpus[i].handoff_parked)info->parked_cpus++;
	}
	sched_lock_release();
	return 0;
}

void sched_handoff_checkpoint(void){
	if(!sched_handoff_pending())return;
	task*t=task_current();
	if(!t||t->is_idle)return;
	for(;;){
		sched_lock_acquire();
		sched_handoff*handoff=sched_active_handoff;
		bool freeze=sched_handoff_requested_locked(t);
		if(!freeze){
			sched_lock_release();
			return;
		}
		if(t->queue_kind!=TASK_QUEUE_NONE||!list_queue_empty(&t->wait_entries)){
			sched_lock_release();
			return;
		}
		sched_timed_remove_locked(t);
		wait_queue_add_locked(&handoff->frozen_wait,t);
		t->state=TASK_UNINTERRUPT;
		t->handoff_frozen=true;
		sched_lock_release();
		cpu_send();
		schedule();
	}
}

void sched_handoff_idle_checkpoint(void){
	if(!sched_handoff_pending())return;
	cpu*c=cpu_get_current();
	sched_cpu*sc=sched_cpu_get(c);
	if(!sc||!sc->idle)return;
	for(;;){
		sched_lock_acquire();
		sched_handoff*handoff=sched_active_handoff;
		bool park=handoff&&c!=handoff->bsp&&handoff->state>=SCHED_HANDOFF_FROZEN;
		if(!park){
			sc->handoff_parked=false;
			sched_lock_release();
			return;
		}
		PANIC_IF(c->task!=sc->idle||sc->switching,"handoff CPU park outside its completed idle context");
		sc->handoff_parked=true;
		sched_cpu_stop_callback stop=handoff->stop_requested?handoff->cpu_stop:NULL;
		void*stop_context=handoff->cpu_stop_context;
		uint64_t generation=__atomic_load_n(&sched_handoff_generation,__ATOMIC_RELAXED);
		sched_lock_release();
		if(stop){
			arch_disable_exceptions();
			(void)stop(c,stop_context);
			/* A returned CPU_OFF call is irreversible failure; stay parked. */
			cpu_freeze();
		}
		/* Spurious IRQ/IPI/exclusive-monitor events must not send every parked
		 * CPU back into sched_lock. The global generation outlives cancelled
		 * tokens; rollback/CPU_OFF publish it before SEV, preserving wakeups
		 * even when the token is freed before this CPU gets to run again. */
		arch_local_irq_enable();
		while(__atomic_load_n(&sched_handoff_generation,__ATOMIC_ACQUIRE)==generation)cpu_wait();
	}
}
