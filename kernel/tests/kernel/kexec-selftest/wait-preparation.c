/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/tests/selftest.h>
#include"kexec-test-private.h"
#include<kernel/task/handoff.h>
#include<kernel/task/sync.h>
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
	selftest_wait_while_state(!__atomic_load_n(&fixture->release,__ATOMIC_ACQUIRE),
		"prepared_wait_released=0"){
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
	selftest_wait_while(!__atomic_load_n(&fixture.ready,__ATOMIC_ACQUIRE))task_msleep(1);
	bool ready=__atomic_load_n(&fixture.ready,__ATOMIC_ACQUIRE);
	kexec_check(ready,"the participant reaches its prepare/verification window");
	if(ready){
		if(early){
			sched_lock_acquire();
			bool registered=worker->handoff_waitable&&!list_queue_empty(&worker->wait_entries);
			sched_lock_release();
			kexec_check(registered,"prepared source registration is immediately visible to handoff wakeups");
		}
		int error=sched_handoff_begin(handoff,selftest_wait_budget());
		if(!error)error=sched_handoff_request_freeze(handoff);
		__atomic_store_n(&fixture.release,true,__ATOMIC_RELEASE);
		if(!error)error=sched_handoff_freeze(handoff,selftest_wait_budget());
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

static int completion_worker(void*context){
	return wait_for_completion_handoff(context);
}

static void freeze_completion(void){
	completion event=completion_initiator("handoff-completion");
	sched_handoff*handoff=sched_handoff_prepare();
	task*worker=task_create_kernel_ex("handoff-completion",completion_worker,&event,TASK_PRIORITY_DEFAULT,false);
	bool started=false;
	if(!kexec_check(handoff&&worker,"prepare a worker waiting for a real completion"))goto done;
	if(!kexec_check(!task_start(worker),"start the freezable completion worker"))goto done;
	started=true;
	bool waiting=false;
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit: if(!waiting)task_msleep(1);",__FILE__,__LINE__);
		do{
			sched_lock_acquire();
			waiting=worker->handoff_waitable&&worker->state==TASK_SLEEP&&!worker->oncpu;
			sched_lock_release();
			if(!waiting)task_msleep(1);
		}while(((!waiting) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	if(!kexec_check(waiting,"completion wait atomically publishes a handoff-safe subscription"))goto done;
	int error=sched_handoff_begin(handoff,selftest_wait_budget());
	if(!error)error=sched_handoff_freeze(handoff,selftest_wait_budget());
	if(!kexec_check(!error,"machine freeze wakes and parks an idle completion waiter"))goto done;
	kexec_check(worker->handoff_frozen&&!event.done&&!event.all,"freezing does not invent or consume an I/O completion");
	complete(&event);
	kexec_check(worker->handoff_frozen&&event.done==1,"a real completion arriving while frozen remains pending");
	kexec_check(!sched_handoff_cancel(handoff),"rollback releases the completion worker");
	int code=-1;
	kexec_check(!task_join(worker,&code)&&!code,"the resumed waiter receives the actual completion");
	worker=NULL;
	kexec_check(!event.done&&!event.all,"the real event is consumed exactly once after rollback");
done:
	if(handoff)(void)sched_handoff_cancel(handoff);
	if(worker){
		if(started){
			complete_all(&event);
			kexec_check(!task_join(worker,NULL),"release an unfinished completion fixture");
		}else task_free(worker);
	}
	if(handoff)kexec_check(!sched_handoff_destroy(handoff),"destroy the completion handoff token");
}

void kexec_test_wait_preparation(void){
	freeze_prepared(true);
	freeze_prepared(false);
	freeze_completion();
}
