/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* A waiter that FUTEX_WAKE counted says so, whatever else ended its wait. */
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/mm/vma.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/signal.h>
#include<kernel/task/syscall.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include"../../task/sched/sched-private.h"

#undef TAG
#define TAG "futex-wake"
#define FUTEX_WAIT 0
#define FUTEX_WAKE 1
#define TEST_WORD 0x3c500000
#define TEST_TIMEOUT 0x3c501000
#define NOT_RUN 1

enum wake_order{
	WAKE_ALONE,
	WAKE_THEN_SIGNAL,
	SIGNAL_THEN_WAKE,
	// the task is made to run as its deadline does it
	TIMEOUT_THEN_WAKE,
	WAKE_THEN_TIMEOUT,
	SIGNAL_ALONE,
	// made to run long before its deadline, as when the kernel hands over
	EARLY_THEN_WAKE,
	WAKE_ORDERS,
};

typedef struct futex_wait_state{
	mm_struct*mm;
	bool timed;
	int result;
}futex_wait_state;

static int futex_wait_worker(void*argument){
	futex_wait_state*state=argument;
	task*current=task_current();
	current->mm=mm_ref(state->mm);
	state->result=(int)syscall_dispatch(SYS_futex,TEST_WORD,FUTEX_WAIT,0,state->timed?TEST_TIMEOUT:0,0,0);
	current->mm=NULL;
	mm_unref(state->mm);
	return 0;
}

static int futex_wake(mm_struct*mm){
	task*current=task_current();
	mm_struct*saved=current->mm;
	current->mm=mm;
	int woken=(int)syscall_dispatch(SYS_futex,TEST_WORD,FUTEX_WAKE,1,0,0,0);
	current->mm=saved;
	return woken;
}

static bool futex_waits(task*worker){
	for(unsigned i=0;i<5000;i++){
		sched_lock_acquire();
		bool waits=worker->state==TASK_SLEEP&&!list_queue_empty(&worker->wait_entries);
		sched_lock_release();
		if(waits)return true;
		task_msleep(1);
	}
	return false;
}

// how many FUTEX_WAKE counted, with what the wait returned; both happen before the waiter, on this CPU, runs
static int futex_order(mm_struct*mm,const cpumask_t*here,enum wake_order order,int*result){
	futex_wait_state state={
		.mm=mm,
		.timed=order==TIMEOUT_THEN_WAKE||order==WAKE_THEN_TIMEOUT||order==EARLY_THEN_WAKE,
		.result=NOT_RUN,
	};
	task*worker=task_create_kernel_ex("futex-wake",futex_wait_worker,&state,TASK_PRIORITY_DEFAULT,false);
	int woken=0;
	*result=NOT_RUN;
	if(!worker)return -ENOMEM;
	if(!(worker->signals=signal_state_new())||sched_task_set_affinity(worker,here)||task_start(worker)){
		task_free(worker);
		return -ENOMEM;
	}
	bool waits=futex_waits(worker);
	if(waits&&order==EARLY_THEN_WAKE){
		task_wake(worker);
		// it is to wait again
		waits=futex_waits(worker);
	}
	uintn_t flags=irq_save();
	if(!waits||order==SIGNAL_THEN_WAKE||order==SIGNAL_ALONE)signal_send(worker,SIGUSR1,SI_KERNEL,0);
	if(order==TIMEOUT_THEN_WAKE)task_wake(worker);
	if(waits&&order!=SIGNAL_ALONE)woken=futex_wake(mm);
	if(order==WAKE_THEN_SIGNAL)signal_send(worker,SIGUSR1,SI_KERNEL,0);
	if(order==WAKE_THEN_TIMEOUT)task_wake(worker);
	irq_restore(flags);
	if(task_join(worker,NULL))return -EIO;
	*result=state.result;
	return waits?woken:-ETIMEDOUT;
}

static int futex_wake_selftest(void){
	static const struct{
		const char*name;
		int woken,result;
	}expect[WAKE_ORDERS]={
		[WAKE_ALONE]={"woken",1,0},
		[WAKE_THEN_SIGNAL]={"woken, then sent a signal",1,0},
		[SIGNAL_THEN_WAKE]={"sent a signal, then woken",1,0},
		[TIMEOUT_THEN_WAKE]={"timed out, then woken",1,0},
		[WAKE_THEN_TIMEOUT]={"woken, then timed out",1,0},
		[SIGNAL_ALONE]={"sent a signal",0,-EINTR},
		[EARLY_THEN_WAKE]={"made to run early, then woken",1,0},
	};
	const struct{
		intn_t tv_sec,tv_nsec;
	}timeout={1000,0};
	task*current=task_current();
	cpumask_t affinity,here;
	unsigned failed=0;
	mm_struct*mm=mm_new();
	if(!mm||mm_map_area(mm,TEST_WORD,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)||
		mm_copy_to_user(mm,TEST_TIMEOUT,&timeout,sizeof(timeout))||sched_task_get_affinity(current,&affinity)){
		log_error("FAIL: cannot create the futex fixture");
		mm_unref(mm);
		return EIO;
	}
	cpumask_zero(&here);
	cpumask_set(&here,(unsigned)cpu_get_current()->index);
	if(sched_task_set_affinity(current,&here)){
		log_error("FAIL: cannot stay on one CPU");
		mm_unref(mm);
		return EIO;
	}
	for(unsigned i=0;i<WAKE_ORDERS;i++){
		int result,woken=futex_order(mm,&here,(enum wake_order)i,&result);
		if(woken==expect[i].woken&&result==expect[i].result)continue;
		failed++;
		log_error("FAIL: a waiter %s: %d counted, wait returned %d",expect[i].name,woken,result);
	}
	(void)sched_task_set_affinity(current,&affinity);
	mm_unref(mm);
	log_info("futex wake self test: %u passed, %u failed",WAKE_ORDERS-failed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(futex_wake,"futex-wake","waiters FUTEX_WAKE counted",futex_wake_selftest,SELFTEST_DEFAULT);
