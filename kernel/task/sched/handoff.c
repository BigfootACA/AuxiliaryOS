/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"handoff-private.h"

sched_handoff*sched_active_handoff;
bool sched_handoff_active;
uint64_t sched_handoff_migration_deadline;
uint64_t sched_handoff_generation;

bool sched_handoff_pending(void){
	return __atomic_load_n(&sched_handoff_active,__ATOMIC_ACQUIRE);
}

static uint64_t deadline_after(uint64_t timeout){
	uint64_t now=timer_read_milliseconds();
	return timeout>UINT64_MAX-now?UINT64_MAX:now+timeout;
}

sched_handoff*sched_handoff_prepare(void){
	task*owner=task_current();
	if(!owner||owner->is_idle||!sched_is_enabled()||!timer_is_initialized())EPRET(ENOTSUP);
	cpu*bsp=cpus_virt_map[0];
	if(!bsp||bsp->status!=CPU_RUNNING||!sched_cpus[0].idle)EPRET(ENODEV);
	sched_handoff*handoff=zalloc(sizeof(*handoff));
	if(!handoff)return NULL;
	handoff->owner=task_get(owner);
	handoff->bsp=bsp;
	handoff->state=SCHED_HANDOFF_PREPARED;
	handoff->frozen_wait=(wait_queue)wait_queue_initiator("machine-handoff");
	return handoff;
}

void sched_handoff_cancel_locked(sched_handoff*handoff,int error){
	bool active=sched_active_handoff==handoff;
	if(active){
		list*l;
		sched_active_handoff=NULL;
		__atomic_store_n(&sched_handoff_active,false,__ATOMIC_RELEASE);
		__atomic_store_n(&sched_handoff_migration_deadline,0,__ATOMIC_RELEASE);
		sched_set_cpu_binding_locked(handoff->owner,handoff->previous_binding);
		if((l=list_first(sched_tasks)))do{
			container_val(t,l,task,all);
			if(!t->handoff_frozen)continue;
			t->handoff_frozen=false;
			if(t->state==TASK_STOPPED)continue;
			wait_queue_remove_task_locked(t);
			sched_enqueue_locked(t);
		}while((l=list_next(l)));
	}
	handoff->state=SCHED_HANDOFF_CANCELLED;
	handoff->error=error;
	if(active)__atomic_add_fetch(&sched_handoff_generation,1,__ATOMIC_RELEASE);
}

void sched_handoff_tick(void){
	uint64_t deadline=__atomic_load_n(&sched_handoff_migration_deadline,__ATOMIC_ACQUIRE);
	if(!deadline||timer_read_milliseconds()<deadline)return;
	bool cancelled=false;
	sched_lock_acquire();
	sched_handoff*handoff=sched_active_handoff;
	if(handoff&&handoff->state==SCHED_HANDOFF_MIGRATING&&timer_read_milliseconds()>=sched_handoff_migration_deadline){
		sched_handoff_cancel_locked(handoff,ETIMEDOUT);
		cancelled=true;
	}
	sched_lock_release();
	if(cancelled)cpu_send();
}

int sched_handoff_begin(sched_handoff*handoff,uint64_t timeout_ms){
	if(!handoff||!timeout_ms)return EINVAL;
	if(task_current()!=handoff->owner)return EPERM;
	sched_lock_acquire();
	int error=0;
	if(sched_active_handoff||handoff->state!=SCHED_HANDOFF_PREPARED)error=EBUSY;
	else{
		handoff->previous_binding=handoff->owner->bound_cpu;
		handoff->state=SCHED_HANDOFF_MIGRATING;
		sched_active_handoff=handoff;
		sched_set_cpu_binding_locked(handoff->owner,handoff->bsp);
		__atomic_store_n(&sched_handoff_active,true,__ATOMIC_RELEASE);
		__atomic_store_n(&sched_handoff_migration_deadline,deadline_after(timeout_ms),__ATOMIC_RELEASE);
	}
	sched_lock_release();
	if(error)return error;
	cpu_send();
	for(;;){
		sched_lock_acquire();
		if(handoff->state==SCHED_HANDOFF_CANCELLED)error=handoff->error?:ECANCELED;
		else if(cpu_get_current()==handoff->bsp){
			handoff->state=SCHED_HANDOFF_DRAINING;
			__atomic_store_n(&sched_handoff_migration_deadline,0,__ATOMIC_RELEASE);
			sched_lock_release();
			cpu_send();
			return 0;
		}
		sched_lock_release();
		if(error)return error;
		task_yield();
	}
}

int sched_handoff_request_freeze(sched_handoff*handoff){
	if(!handoff)return EINVAL;
	if(task_current()!=handoff->owner)return EPERM;
	sched_lock_acquire();
	int error=0;
	if(sched_active_handoff!=handoff)error=EBUSY;
	else if(handoff->state==SCHED_HANDOFF_DRAINING){
		handoff->state=SCHED_HANDOFF_FREEZING;
		list*l;
		if((l=list_first(sched_tasks)))do{
			container_val(t,l,task,all);
			if(t==handoff->owner||!t->handoff_waitable||t->handoff_late)continue;
			if(t->state!=TASK_SLEEP&&t->state!=TASK_UNINTERRUPT)continue;
			wait_queue_remove_task_locked(t);
			sched_enqueue_locked(t);
		}while((l=list_next(l)));
	}else if(handoff->state!=SCHED_HANDOFF_FREEZING&&handoff->state!=SCHED_HANDOFF_FROZEN)error=EBUSY;
	sched_lock_release();
	if(!error){
		cpu_send();
		sched_notify();
	}
	return error;
}

int sched_handoff_freeze(sched_handoff*handoff,uint64_t timeout_ms){
	if(!timeout_ms)return EINVAL;
	return sched_handoff_freeze_until(handoff,deadline_after(timeout_ms),NULL,NULL);
}

int sched_handoff_freeze_until(sched_handoff*handoff,uint64_t deadline,bool(*cancelled)(void*),void*arg){
	if(!handoff)return EINVAL;
	if(task_current()!=handoff->owner)return EPERM;
	if(cancelled&&cancelled(arg))return ECANCELED;
	int requested=sched_handoff_request_freeze(handoff);
	if(requested)return requested;
	struct{pid_t pid;const char*name;const char*waiting;}unfrozen[24];
	size_t unfrozen_count=0;
	for(;;){
		bool frozen=false;
		int error=0;
		sched_lock_acquire();
		if(sched_active_handoff!=handoff||handoff->state==SCHED_HANDOFF_COMMITTED)error=EBUSY;
		else if(handoff->state!=SCHED_HANDOFF_FREEZING&&handoff->state!=SCHED_HANDOFF_FROZEN)error=EBUSY;
		else if(cancelled&&cancelled(arg))error=ECANCELED;
		else if((!cancelled||timer_read_milliseconds()<deadline)&&sched_handoff_tasks_ready_locked(handoff)){
			handoff->state=SCHED_HANDOFF_FROZEN;
			frozen=sched_handoff_cpus_ready_locked(handoff);
		}
		if(!error&&!frozen&&timer_read_milliseconds()>=deadline){
			if(cancelled){
				sched_handoff_cancel_locked(handoff,ETIMEDOUT);
				sched_lock_release();
				cpu_send();
				return ETIMEDOUT;
			}
			/* Name every task that never reached a freeze point. */
			list*l;
			if((l=list_first(sched_tasks)))do{
				container_val(t,l,task,all);
				if(t==handoff->owner||t->is_idle||t->handoff_frozen||
				   t->state==TASK_ZOMBIE||t->state==TASK_DEAD||unfrozen_count==ARRAY_SIZE(unfrozen))continue;
				unfrozen[unfrozen_count].pid=t->pid;
				unfrozen[unfrozen_count].name=t->name;
				unfrozen[unfrozen_count].waiting=t->waiting?t->waiting->name:NULL;
				unfrozen_count++;
			}while((l=list_next(l)));
			sched_handoff_capture_failure_locked(handoff);
			sched_handoff_cancel_locked(handoff,ETIMEDOUT);
			error=ETIMEDOUT;
		}
		sched_lock_release();
		if(error){
			cpu_send();
			if(error==ETIMEDOUT){
				const sched_handoff_failure*f=&sched_handoff_last_failure;
				for(size_t i=0;i<unfrozen_count;i++)
					log_warn("handoff freeze: task %d (%s) not frozen, waiting '%s'",(int)unfrozen[i].pid,
						 unfrozen[i].name?:"?",unfrozen[i].waiting?:"");
				log_warn("handoff freeze timed out on task %d: reason %u state %u queue %u waitable %u timed %u waiting '%s'",
					 (int)f->blocking,(unsigned)f->reason,(unsigned)f->state,(unsigned)f->queue,
					 f->waitable,f->timed,f->waiting);
				for(unsigned i=0;i<f->frame_count;i++)log_warn("handoff freeze frame %u: %#lx",i,(unsigned long)f->frames[i]);
			}
			return error;
		}
		if(frozen)return 0;
		cpu_send();
		task_msleep(1);
	}
}

int sched_handoff_cancel(sched_handoff*handoff){
	if(!handoff)return EINVAL;
	if(task_current()!=handoff->owner)return EPERM;
	sched_lock_acquire();
	int error=handoff->state==SCHED_HANDOFF_COMMITTED?EBUSY:0;
	if(!error&&handoff->state!=SCHED_HANDOFF_CANCELLED)sched_handoff_cancel_locked(handoff,0);
	sched_lock_release();
	if(!error)cpu_send();
	return error;
}

int sched_handoff_destroy(sched_handoff*handoff){
	if(!handoff)return EINVAL;
	sched_lock_acquire();
	bool busy=sched_active_handoff==handoff||handoff->state==SCHED_HANDOFF_COMMITTED;
	sched_lock_release();
	if(busy)return EBUSY;
	task_put(handoff->owner);
	free(handoff);
	return 0;
}

void sched_handoff_task_exit(task*t){
	bool cancelled=false;
	sched_lock_acquire();
	if(sched_active_handoff&&sched_active_handoff->owner==t&&sched_active_handoff->state!=SCHED_HANDOFF_COMMITTED){
		sched_handoff_cancel_locked(sched_active_handoff,ECANCELED);
		cancelled=true;
	}
	sched_lock_release();
	if(cancelled)cpu_send();
}

int sched_handoff_commit(sched_handoff*handoff){
	if(!handoff)return EINVAL;
	if(task_current()!=handoff->owner)return EPERM;
	sched_lock_acquire();
	bool ready=sched_active_handoff==handoff&&handoff->state==SCHED_HANDOFF_FROZEN&&cpu_get_current()==handoff->bsp;
	if(ready)ready=sched_handoff_tasks_ready_locked(handoff)&&sched_handoff_cpus_ready_locked(handoff);
	if(ready){
		handoff->state=SCHED_HANDOFF_COMMITTED;
		__atomic_store_n(&sched_enabled,false,__ATOMIC_RELEASE);
	}
	sched_lock_release();
	return ready?0:EBUSY;
}

int sched_handoff_set_cpu_stop(sched_handoff*handoff,sched_cpu_stop_callback stop,void*context){
	if(!handoff||!stop)return EINVAL;
	if(task_current()!=handoff->owner)return EPERM;
	sched_lock_acquire();
	int error=handoff->state!=SCHED_HANDOFF_PREPARED||handoff->cpu_stop?EBUSY:0;
	if(!error){
		handoff->cpu_stop=stop;
		handoff->cpu_stop_context=context;
	}
	sched_lock_release();
	return error;
}

int sched_handoff_stop_cpus(sched_handoff*handoff){
	if(!handoff)return EINVAL;
	if(task_current()!=handoff->owner)return EPERM;
	sched_lock_acquire();
	int error=sched_active_handoff!=handoff||handoff->state!=SCHED_HANDOFF_COMMITTED||!handoff->cpu_stop?EBUSY:0;
	if(!error){
		handoff->stop_requested=true;
		__atomic_add_fetch(&sched_handoff_generation,1,__ATOMIC_RELEASE);
	}
	sched_lock_release();
	if(!error)cpu_send();
	return error;
}
