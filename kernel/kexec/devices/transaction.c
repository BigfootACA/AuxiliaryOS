/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"device-handoff-private.h"
#include<kernel/soc/dma.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>

static bool covered_dma_owner(device*owner,void*context){
	device_handoff_plan*plan=context;
	for(size_t i=0;i<plan->count;i++){
		device_handoff_record*record=plan->records+i;
		device_handoff_participant*participant=record->participant;
		if(participant->ops->owns_dma&&participant->ops->owns_dma(participant,record->prepared,owner))return true;
	}
	return false;
}

static void release_prepared(device_handoff_plan*plan,bool rollback){
	if(rollback)for(size_t i=plan->count;i>0;i--){
		device_handoff_record*record=plan->records+i-1;
		if(record->drain_started)record->participant->ops->rollback(record->participant,record->prepared);
	}
	for(size_t i=plan->count;i>0;i--){
		device_handoff_record*record=plan->records+i-1;
		device_handoff_participant*participant=record->participant;
		if(record->preparation_started)participant->ops->release(participant,record->prepared);
		record->prepared=NULL;
		record->preparation_started=false;
		record->drain_started=false;
	}
	device_handoff_unclaim(plan);
}

device_handoff_plan*device_handoff_prepare(void){
	device_handoff_plan*plan=zalloc(sizeof(*plan));
	if(!plan)return NULL;
	mutex_init(&plan->lock,"device-handoff-plan");
	plan->state=DEVICE_HANDOFF_PREPARING;
	plan->operating=true;
	int error=device_handoff_capture(plan);
	if(!error)for(size_t i=0;i<plan->count;i++){
		device_handoff_record*record=plan->records+i;
		record->preparation_started=true;
		error=record->participant->ops->prepare(record->participant,&record->prepared);
		if(error){
			log_warn("device handoff %s prepare failed: %s", record->participant->name,
				 strerror(error));
			break;
		}
	}
	if(!error)error=dma_handoff_check_coverage(covered_dma_owner,plan);
	if(error){
		release_prepared(plan,false);
		free(plan);
		errno=error;
		return NULL;
	}
	__atomic_store_n(&plan->state,DEVICE_HANDOFF_READY,__ATOMIC_RELEASE);
	plan->operating=false;
	return plan;
}

device_handoff_plan*device_handoff_prepare_timeout(uint64_t timeout_ms){
	if(!timeout_ms)return device_handoff_prepare();
	if(!sched_is_enabled()||!timer_is_initialized())EPRET(ENOTSUP);
	uint64_t now=timer_read_milliseconds();
	uint64_t deadline=timeout_ms>UINT64_MAX-now?UINT64_MAX:now+timeout_ms;
	for(;;){
		device_handoff_plan*plan=device_handoff_prepare();
		if(plan||errno!=EBUSY)return plan;
		/* Another prepared owner may be freezing this caller. Do not wait
		 * for its reservation while preventing that owner's freeze boundary. */
		if(device_handoff_reservation_held())return NULL;
		if(timer_read_milliseconds()>=deadline)EPRET(ETIMEDOUT);
		task_msleep(1);
	}
}

int device_handoff_drain_timeout(device_handoff_plan*plan,uint64_t timeout_ms){
	if(!plan)return EINVAL;
	uint64_t deadline=0;
	if(timeout_ms){
		if(!sched_is_enabled()||!timer_is_initialized())return ENOTSUP;
		uint64_t now=timer_read_milliseconds();
		deadline=timeout_ms>UINT64_MAX-now?UINT64_MAX:now+timeout_ms;
	}
	mutex_lock_uninterruptible(&plan->lock);
	if(plan->operating||plan->state!=DEVICE_HANDOFF_READY){
		mutex_unlock(&plan->lock);
		return EBUSY;
	}
	plan->operating=true;
	__atomic_store_n(&plan->state,DEVICE_HANDOFF_DRAINING,__ATOMIC_RELEASE);
	mutex_unlock(&plan->lock);
	int error=dma_handoff_check_coverage(covered_dma_owner,plan);
	for(size_t i=0;!error&&i<plan->count;i++){
		if(deadline&&timer_read_milliseconds()>=deadline){
			error=ETIMEDOUT;
			break;
		}
		device_handoff_record*record=plan->records+i;
		record->drain_started=true;
		error=record->participant->ops->drain(record->participant,record->prepared);
		if(error){
			log_warn("device handoff %s drain failed: %s",record->participant->name,strerror(error));
			break;
		}
	}
	if(!error)error=dma_handoff_check_coverage(covered_dma_owner,plan);
	if(error)release_prepared(plan,true);
	mutex_lock_uninterruptible(&plan->lock);
	__atomic_store_n(&plan->state,error?DEVICE_HANDOFF_CANCELLED:DEVICE_HANDOFF_DRAINED,__ATOMIC_RELEASE);
	plan->operating=false;
	mutex_unlock(&plan->lock);
	return error;
}

int device_handoff_drain(device_handoff_plan*plan){
	return device_handoff_drain_timeout(plan,0);
}

int device_handoff_cancel(device_handoff_plan*plan){
	if(!plan)return EINVAL;
	mutex_lock_uninterruptible(&plan->lock);
	bool terminal=plan->state==DEVICE_HANDOFF_STOPPING||plan->state==DEVICE_HANDOFF_STOPPED;
	if(plan->operating||terminal){
		mutex_unlock(&plan->lock);
		return EBUSY;
	}
	if(plan->state==DEVICE_HANDOFF_CANCELLED){
		mutex_unlock(&plan->lock);
		return 0;
	}
	plan->operating=true;
	bool rollback=plan->state==DEVICE_HANDOFF_DRAINED;
	mutex_unlock(&plan->lock);
	release_prepared(plan,rollback);
	mutex_lock_uninterruptible(&plan->lock);
	__atomic_store_n(&plan->state,DEVICE_HANDOFF_CANCELLED,__ATOMIC_RELEASE);
	plan->operating=false;
	mutex_unlock(&plan->lock);
	return 0;
}

int device_handoff_destroy(device_handoff_plan*plan){
	if(!plan)return EINVAL;
	int error=device_handoff_cancel(plan);
	if(error)return error;
	free(plan);
	return 0;
}

int device_handoff_stop(device_handoff_plan*plan){
	if(!plan)return EINVAL;
	mutex_lock_uninterruptible(&plan->lock);
	if(plan->operating||plan->state!=DEVICE_HANDOFF_DRAINED){
		mutex_unlock(&plan->lock);
		return EBUSY;
	}
	plan->operating=true;
	__atomic_store_n(&plan->state,DEVICE_HANDOFF_STOPPING,__ATOMIC_RELEASE);
	mutex_unlock(&plan->lock);
	int error=0;
	for(size_t i=0;i<plan->count;i++){
		device_handoff_record*record=plan->records+i;
		error=record->participant->ops->stop(record->participant,record->prepared);
		if(error){
			/* Stop failures are terminal; keep the culprit for the panic. */
			plan->stop_failed=record->participant->name;
			plan->stop_error=error;
			break;
		}
	}
	mutex_lock_uninterruptible(&plan->lock);
	if(!error)__atomic_store_n(&plan->state,DEVICE_HANDOFF_STOPPED,__ATOMIC_RELEASE);
	plan->operating=false;
	mutex_unlock(&plan->lock);
	return error;
}

device_handoff_state device_handoff_get_state(device_handoff_plan*plan){
	return plan?__atomic_load_n(&plan->state,__ATOMIC_ACQUIRE):DEVICE_HANDOFF_CANCELLED;
}

const char*device_handoff_stop_failure(device_handoff_plan*plan,int*error){
	if(error)*error=plan?plan->stop_error:0;
	return plan?plan->stop_failed:NULL;
}

size_t device_handoff_count(device_handoff_plan*plan){
	return plan?plan->count:0;
}
