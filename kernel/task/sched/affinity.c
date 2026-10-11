/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"handoff-private.h"

void sched_set_cpu_binding_locked(task*t,cpu*target){
	bool queued=t->queue_kind==TASK_QUEUE_READY;
	if(queued)sched_unlink_ready_locked(t);
	__atomic_store_n(&t->bound_cpu,target,__ATOMIC_RELEASE);
	if(queued)sched_enqueue_locked(t);
	t->need_resched=true;
}

int task_bind_cpu(task*t,int index){
	if(!t||index<-1||index>=(int)SCHED_MAX_CPUS)return EINVAL;
	cpu*target=index>=0?cpus_virt_map[index]:NULL;
	if(index>=0&&(!target||target->status!=CPU_RUNNING))return ENODEV;
	sched_lock_acquire();
	int error=0;
	if(t->is_idle)error=EPERM;
	else if(t->state==TASK_ZOMBIE||t->state==TASK_DEAD)error=ESRCH;
	else if(sched_active_handoff)error=EBUSY;
	else{
		sched_set_cpu_binding_locked(t,target);
	}
	sched_lock_release();
	if(!error)cpu_send();
	return error;
}

int task_get_cpu_binding(task*t,int*index){
	if(!t||!index)return EINVAL;
	sched_lock_acquire();
	cpu*binding=t->bound_cpu;
	*index=binding?(int)binding->index:-1;
	sched_lock_release();
	return 0;
}

bool sched_handoff_eligible_locked(task*t,cpu*c){
	if(t->bound_cpu&&t->bound_cpu!=c)return false;
	if(t->handoff_frozen)return false;
	sched_handoff*handoff=sched_active_handoff;
	if(handoff&&handoff->state>=SCHED_HANDOFF_FROZEN&&t!=handoff->owner&&!t->is_idle)return false;
	return true;
}

bool sched_handoff_start_allowed_locked(void){
	return sched_active_handoff==NULL;
}

bool sched_cpu_has_ready_work(cpu*c){
	if(__atomic_load_n(&sched_ready_count,__ATOMIC_ACQUIRE)==0)return false;
	if(__atomic_load_n(&sched_unbound_ready,__ATOMIC_ACQUIRE)>0)return true;
	sched_cpu*sc=sched_cpu_get(c);
	return sc&&__atomic_load_n(&sc->bound_ready,__ATOMIC_ACQUIRE)>0;
}
