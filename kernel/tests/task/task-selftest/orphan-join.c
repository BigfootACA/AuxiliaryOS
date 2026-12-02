/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "task-orphan-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>

/* A driver thread started by a short-lived boot worker is joined by the
 * driver that keeps it, not by the worker that happened to create it. */

#define ORPHAN_CHILD_CODE 7

typedef struct orphan_join_state{
	task*child;
	volatile bool release;
}orphan_join_state;

static int orphan_child(void*argument){
	orphan_join_state*state=argument;
	while(!__atomic_load_n(&state->release,__ATOMIC_ACQUIRE))task_msleep(1);
	return ORPHAN_CHILD_CODE;
}

static int orphan_creator(void*argument){
	orphan_join_state*state=argument;
	task*child=task_create_kernel_ex("orphan-child",orphan_child,state,TASK_PRIORITY_DEFAULT,false);
	if(!child)return ENOMEM;
	if(task_start(child)!=0){
		task_free(child);
		return EIO;
	}
	__atomic_store_n(&state->child,child,__ATOMIC_RELEASE);
	return 0;
}

static int task_orphan_join_self_test(void){
	orphan_join_state state={0};
	int creator_code=-1,child_code=-1,creator_joined,child_joined=ENOENT;
	task*creator=task_create_kernel_ex("orphan-creator",orphan_creator,&state,TASK_PRIORITY_DEFAULT,false);
	if(!creator)return ENOMEM;
	if(task_start(creator)!=0){
		task_free(creator);
		return EIO;
	}
	creator_joined=task_join(creator,&creator_code);
	task*child=__atomic_load_n(&state.child,__ATOMIC_ACQUIRE);
	__atomic_store_n(&state.release,true,__ATOMIC_RELEASE);
	if(child)child_joined=task_join(child,&child_code);
	if(!creator_joined&&!creator_code&&!child_joined&&child_code==ORPHAN_CHILD_CODE){
		log_debug("task orphan join selftest passed");
		return 0;
	}
	log_error(
		"task orphan join selftest failed: creator %d/%d child %d/%d",
		creator_joined,creator_code,child_joined,child_code
	);
	return EIO;
}

REGISTER_SELFTEST(
	task_orphan_join,"task-orphan-join","sched_selftest",
	"orphaned kernel thread join self test",task_orphan_join_self_test,
	SELFTEST_DEFAULT
);
