/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/tests/selftest.h>
#include"handoff-test-private.h"

typedef struct mutex_probe{
	mutex lock;
	bool acquired;
}mutex_probe;

static int mutex_worker(void*context){
	mutex_probe*probe=context;
	int error=mutex_lock_handoff(&probe->lock);
	if(error)return error;
	probe->acquired=true;
	mutex_unlock(&probe->lock);
	return 0;
}

void handoff_mutex_test(void){
	mutex_probe probe={.lock=mutex_initiator("handoff-mutex")};
	sched_handoff*token=sched_handoff_prepare();
	task*worker=task_create_kernel_ex("handoff-mutex",mutex_worker,&probe,TASK_PRIORITY_DEFAULT,false);
	bool started=false,held=false;
	if(!handoff_check(token&&worker,"prepare a contended freezable mutex acquisition"))goto done;
	held=!mutex_lock(&probe.lock);
	if(!handoff_check(held,"the owner keeps the mutex unavailable to its peer"))goto done;
	started=!task_start(worker);
	if(!handoff_check(started,"start the freezable mutex waiter"))goto done;
	bool waiting=false;
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit: if(!waiting)task_msleep(1);",__FILE__,__LINE__);
		do{
			sched_lock_acquire();
			waiting=worker->handoff_waitable&&worker->waiting==&probe.lock.wait&&!worker->oncpu;
			sched_lock_release();
			if(!waiting)task_msleep(1);
		}while(((!waiting) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	if(!handoff_check(waiting,"mutex contention publishes an atomic handoff-safe wait"))goto done;
	int error=sched_handoff_begin(token,selftest_wait_budget());
	if(!error)error=sched_handoff_freeze(token,selftest_wait_budget());
	if(!handoff_check(!error,"freeze a mutex waiter without acquiring its owner's mutex"))goto done;
	handoff_check(worker->handoff_frozen&&mutex_is_locked(&probe.lock)&&!probe.acquired,"freezing preserves real mutex ownership");
	mutex_unlock(&probe.lock);
	held=false;
	task_msleep(5);
	handoff_check(worker->handoff_frozen&&!probe.acquired,"unlocking cannot run a frozen mutex waiter");
done:
	if(token)(void)sched_handoff_cancel(token);
	if(held)mutex_unlock(&probe.lock);
	if(started){
		int code=-1;
		handoff_check(!task_join(worker,&code)&&!code&&probe.acquired,"rollback lets the mutex waiter acquire and release exactly once");
	}else if(worker)task_free(worker);
	if(token)handoff_check(!sched_handoff_destroy(token),"release the mutex handoff token");
}
