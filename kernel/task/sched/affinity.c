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

int sched_cpu_set_exclusive(int index,bool exclusive){
	if(index<0||index>=(int)SCHED_MAX_CPUS||index>=64)return EINVAL;
	cpu*target=cpus_virt_map[index];
	if(!target||target->status!=CPU_RUNNING)return ENODEV;
	sched_lock_acquire();
	sched_cpu*sc=sched_cpu_get(target);
	sc->exclusive=exclusive;
	if(exclusive)__atomic_fetch_or(&sched_exclusive_mask,ULL(1)<<index,__ATOMIC_RELEASE);
	else __atomic_fetch_and(&sched_exclusive_mask,~(ULL(1)<<index),__ATOMIC_RELEASE);
	/* Move an unbound task off at its next return to user space. */
	task*running=target->task;
	if(exclusive&&running&&!running->is_idle&&!running->bound_cpu)running->need_resched=true;
	sched_lock_release();
	if(exclusive)(void)irq_send_ipi(SCHED_WAKE_SGI,ULL(1)<<index);
	else cpu_send();
	return 0;
}

bool sched_handoff_eligible_locked(task*t,cpu*c){
	if(t->bound_cpu&&t->bound_cpu!=c)return false;
	if(!t->bound_cpu&&!t->is_idle&&c&&sched_cpu_get(c)->exclusive)return false;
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
	sched_cpu*sc=sched_cpu_get(c);
	if(__atomic_load_n(&sched_unbound_ready,__ATOMIC_ACQUIRE)>0&&!(sc&&sc->exclusive))return true;
	return sc&&__atomic_load_n(&sc->bound_ready,__ATOMIC_ACQUIRE)>0;
}
