/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"handoff-private.h"

static void release_guard(spinlock*guard,uintn_t*flags){
	if(!guard)return;
	if(flags)spinlock_unlock_irqrestore(guard,*flags);
	else spinlock_unlock(guard);
}

static void acquire_guard(spinlock*guard,uintn_t*flags){
	if(!guard)return;
	if(flags)*flags=spinlock_lock_irqsave(guard);
	else spinlock_lock(guard);
}

static int handoff_wait(
	wait_queue*wq,spinlock*guard,uintn_t*flags,uint64_t timeout_ms,
	bool(*ready)(void*),void*priv,bool interruptible
){
	if(!wq||(flags&&!guard))return EINVAL;
	task*t=task_current();
	if(!t||t->is_idle||!sched_is_enabled())return ENOTSUP;
	if(timeout_ms&&!timer_is_initialized())return ENOTSUP;
	uint64_t now=timer_read_milliseconds();
	uint64_t deadline=timeout_ms>UINT64_MAX-now?UINT64_MAX:now+timeout_ms;
	sched_lock_acquire();
	if(ready&&ready(priv)){
		sched_lock_release();
		return -1;
	}
	if(interruptible&&(ready?signal_pending_fatal(t):signal_pending(t))){
		sched_lock_release();
		return EINTR;
	}
	if(sched_handoff_requested_locked(t)){
		sched_lock_release();
		release_guard(guard,flags);
		sched_handoff_checkpoint();
		acquire_guard(guard,flags);
		return 0;
	}
	t->handoff_waitable=true;
	wait_queue_add_locked(wq,t);
	if(timeout_ms){
		t->wake_at=deadline?:1;
		sched_timed_add_locked(t);
	}
	sched_lock_release();
	release_guard(guard,flags);
	schedule();
	sched_lock_acquire();
	t->handoff_waitable=false;
	sched_lock_release();
	/* A freezing wake detached the ordinary wait before scheduling us. */
	sched_handoff_checkpoint();
	acquire_guard(guard,flags);
	if(interruptible&&(ready?signal_pending_fatal(t):signal_pending(t)))return EINTR;
	return timeout_ms&&timer_read_milliseconds()>=deadline?ETIMEDOUT:0;
}

int sched_handoff_wait(wait_queue*wq,spinlock*guard,uintn_t*flags,uint64_t timeout_ms){
	return handoff_wait(wq,guard,flags,timeout_ms,NULL,NULL,true);
}

int sched_handoff_wait_uninterruptible(
	wait_queue*wq,spinlock*guard,uintn_t*flags,uint64_t timeout_ms
){
	return handoff_wait(wq,guard,flags,timeout_ms,NULL,NULL,false);
}

int sched_handoff_wait_until(wait_queue*wq,bool(*ready)(void*),void*priv){
	int r;
	if(!ready)return EINVAL;
	do{r=handoff_wait(wq,NULL,NULL,0,ready,priv,true);}while(!r);
	return r==-1?0:r;
}
