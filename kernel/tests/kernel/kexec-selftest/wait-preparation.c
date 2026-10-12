/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kexec-test-private.h"
#include<kernel/task/handoff.h>
#include<kernel/time/timer.h>
#include<platform.h>

typedef struct prepared_wait_fixture{
	wait_queue queues[2];
	volatile bool ready;
	volatile bool release;
	bool prepare_early;
}prepared_wait_fixture;

extern void kexec_test_wait_preparation(void);

static int prepared_worker(void*context){
	prepared_wait_fixture*fixture=context;
	wait_queue*queues[]={fixture->queues,fixture->queues+1};
	wait_queue_entry entries[2];
	int error=0;
	if(fixture->prepare_early)error=wait_queue_prepare_many(entries,queues,ARRAY_SIZE(queues),0,false);
	if(error)return error;
	__atomic_store_n(&fixture->ready,true,__ATOMIC_RELEASE);
	uint64_t deadline=timer_read_milliseconds()+3000;
	while(!__atomic_load_n(&fixture->release,__ATOMIC_ACQUIRE)){
		if(timer_read_milliseconds()>=deadline){
			if(fixture->prepare_early)wait_queue_cancel_prepared();
			return ETIMEDOUT;
		}
		/* Yield in the marked-sleep verification window, matching a blocking
		 * poll recheck or preemption before sleep_prepared. */
		task_yield();
	}
	if(!fixture->prepare_early)error=wait_queue_prepare_many(entries,queues,ARRAY_SIZE(queues),0,false);
	if(error)return error;
	return wait_queue_sleep_prepared();
}

static void freeze_prepared(bool early){
	prepared_wait_fixture fixture={
		.queues={wait_queue_initiator("handoff-prepare-a"),wait_queue_initiator("handoff-prepare-b")},
		.prepare_early=early,
	};
	sched_handoff*handoff=sched_handoff_prepare();
	task*worker=task_create_kernel_ex("handoff-verify",prepared_worker,&fixture,16,false);
	if(!kexec_check(handoff&&worker,"prepare a real handoff participant paused before multi-queue sleep"))goto done;
	if(!kexec_check(!task_start(worker),"start the prepared-wait participant")){
		task_free(worker);
		worker=NULL;
		goto done;
	}
	uint64_t deadline=timer_read_milliseconds()+2000;
	while(!__atomic_load_n(&fixture.ready,__ATOMIC_ACQUIRE)&&timer_read_milliseconds()<deadline)task_msleep(1);
	bool ready=__atomic_load_n(&fixture.ready,__ATOMIC_ACQUIRE);
	kexec_check(ready,"the participant reaches its prepare/verification window");
	if(ready){
		if(early){
			sched_lock_acquire();
			bool registered=worker->handoff_waitable&&!list_queue_empty(&worker->wait_entries);
			sched_lock_release();
			kexec_check(registered,"prepared source registration is immediately visible to handoff wakeups");
		}
		int error=sched_handoff_begin(handoff,1000);
		if(!error)error=sched_handoff_request_freeze(handoff);
		__atomic_store_n(&fixture.release,true,__ATOMIC_RELEASE);
		if(!error)error=sched_handoff_freeze(handoff,2000);
		kexec_check(!error,early?"freeze wakes a participant preempted before sleep_prepared":"late wait preparation cannot sleep behind an active freeze");
	}
	__atomic_store_n(&fixture.release,true,__ATOMIC_RELEASE);
	(void)sched_handoff_cancel(handoff);
	(void)wait_queue_wake_all(fixture.queues);
	(void)wait_queue_wake_all(fixture.queues+1);
	int code=-1;
	kexec_check(!task_join(worker,&code)&&!code,"rollback releases the prepared participant without stale subscriptions");
	worker=NULL;
done:
	if(worker)task_free(worker);
	if(handoff){
		(void)sched_handoff_cancel(handoff);
		kexec_check(!sched_handoff_destroy(handoff),"destroy the prepared-wait handoff token");
	}
}

void kexec_test_wait_preparation(void){
	freeze_prepared(true);
	freeze_prepared(false);
}
