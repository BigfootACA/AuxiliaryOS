/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "task-orphan-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<kernel/mm/page.h>
#include<kernel/soc/cpu.h>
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

typedef struct remote_join_state{
	task*child;
	task*waiter;
	volatile bool release;
	volatile bool waiter_blocked;
}remote_join_state;

static int remote_join_child(void*argument){
	remote_join_state*state=argument;
	while(!__atomic_load_n(&state->release,__ATOMIC_ACQUIRE))task_msleep(1);
	return ORPHAN_CHILD_CODE;
}

static int remote_join_releaser(void*argument){
	remote_join_state*state=argument;
	for(unsigned int attempt=0;attempt<1000;attempt++){
		bool waiting;
		sched_lock_acquire();
		waiting=state->waiter->waiting==&state->child->exited;
		sched_lock_release();
		if(waiting){
			__atomic_store_n(&state->waiter_blocked,true,__ATOMIC_RELEASE);
			break;
		}
		task_msleep(1);
	}
	__atomic_store_n(&state->release,true,__ATOMIC_RELEASE);
	return __atomic_load_n(&state->waiter_blocked,__ATOMIC_ACQUIRE)?0:ETIMEDOUT;
}

static int task_remote_join_self_test(void){
	task*waiter=task_current();
	cpu*current_cpu=cpu_get_current(),*remote=NULL;
	task*child=NULL,*releaser=NULL;
	remote_join_state state={.waiter=waiter};
	cpumask_t old_affinity,current_mask,remote_mask;
	int child_code=-1,releaser_code=-1,result=EIO;
	bool waiter_pinned=false,child_started=false,releaser_started=false;
	if(!waiter||!current_cpu)return ENODEV;
	for(unsigned int index=0;index<CPU_MAX_COUNT;index++){
		cpu*c=cpus_virt_map[index];
		if(c&&c!=current_cpu&&c->status==CPU_RUNNING){
			remote=c;
			break;
		}
	}
	if(!remote){
		log_debug("task remote join wakeup selftest skipped without SMP");
		return 0;
	}
	if(sched_task_get_affinity(waiter,&old_affinity))return EIO;
	cpumask_zero(&current_mask);
	cpumask_set(&current_mask,(unsigned)current_cpu->index);
	cpumask_zero(&remote_mask);
	cpumask_set(&remote_mask,(unsigned)remote->index);
	if(sched_task_set_affinity(waiter,&current_mask))return EIO;
	waiter_pinned=true;
	child=task_create_kernel_ex("remote-join-child",remote_join_child,
		&state,TASK_PRIORITY_DEFAULT,false);
	releaser=task_create_kernel_ex("remote-join-releaser",remote_join_releaser,
		&state,TASK_PRIORITY_DEFAULT,false);
	if(!child||!releaser)goto out;
	state.child=child;
	if(sched_task_set_affinity(child,&remote_mask)||
		sched_task_set_affinity(releaser,&remote_mask))goto out;
	if(task_start(child))goto out;
	child_started=true;
	if(task_start(releaser))goto out;
	releaser_started=true;
	if(!task_join(child,&child_code)){
		child=NULL;
		child_started=false;
	}
	if(!task_join(releaser,&releaser_code)){
		releaser=NULL;
		releaser_started=false;
	}
	result=child_code==ORPHAN_CHILD_CODE&&!releaser_code&&
		__atomic_load_n(&state.waiter_blocked,__ATOMIC_ACQUIRE)?0:EIO;
	if(!result)log_debug("task remote join wakeup selftest passed");
	else log_error("task remote join wakeup selftest failed");
out:
	__atomic_store_n(&state.release,true,__ATOMIC_RELEASE);
	if(child_started&&task_join(child,NULL))task_free(child);
	else if(child&&!child_started)task_free(child);
	if(releaser_started&&task_join(releaser,NULL))task_free(releaser);
	else if(releaser&&!releaser_started)task_free(releaser);
	if(waiter_pinned)(void)sched_task_set_affinity(waiter,&old_affinity);
	return result;
}

REGISTER_SELFTEST(
	task_orphan_join,"task-orphan-join","sched_selftest",
	"orphaned kernel thread join self test",task_orphan_join_self_test,
	SELFTEST_DEFAULT
);
REGISTER_SELFTEST(
	task_remote_join,"task-remote-join","sched_selftest",
	"cross-CPU joiner wakeup self test",task_remote_join_self_test,
	SELFTEST_DEFAULT
);
