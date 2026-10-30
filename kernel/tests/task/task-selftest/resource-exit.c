/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "task-exit-test"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/context.h>
#include<kernel/task/task.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/fd.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>

typedef struct exit_resource_state{
	task*owner;
	volatile unsigned installed;
	volatile unsigned closed;
	volatile unsigned detached;
	volatile unsigned before_zombie;
}exit_resource_state;

static int exit_resource_close(file*f){
	exit_resource_state*state=f?f->userdata:NULL;
	if(unlikely(!state||!state->owner))return EINVAL;
	if(!state->owner->files&&!state->owner->fs)
		__atomic_add_fetch(&state->detached,1,__ATOMIC_RELEASE);
	if(state->owner->state!=TASK_ZOMBIE&&state->owner->state!=TASK_DEAD)
		__atomic_add_fetch(&state->before_zombie,1,__ATOMIC_RELEASE);
	__atomic_add_fetch(&state->closed,1,__ATOMIC_RELEASE);
	return 0;
}

static const file_operations exit_resource_ops={.close=exit_resource_close};

static int exit_resource_worker(void*arg){
	exit_resource_state*state=arg;
	file*descriptor,*cwd;
	task*current=task_current();
	int fd;
	if(unlikely(!state||!current))return EINVAL;
	if(unlikely(!(current->files=fdtable_new())))return ENOMEM;
	if(unlikely(!(descriptor=file_new())))return ENOMEM;
	descriptor->ops=&exit_resource_ops;
	descriptor->userdata=state;
	if(unlikely((fd=fd_install(descriptor,0,0))<0)){
		file_unref(descriptor);
		return -fd;
	}
	if(unlikely(!(cwd=file_new())))return ENOMEM;
	cwd->ops=&exit_resource_ops;
	cwd->userdata=state;
	task_set_cwd(current,cwd);
	file_unref(cwd);
	__atomic_store_n(&state->installed,1,__ATOMIC_RELEASE);
	return 0;
}

static bool exit_resource_wait(volatile unsigned*value,unsigned wanted){
	uint64_t deadline=timer_read_milliseconds()+200;
	while(__atomic_load_n(value,__ATOMIC_ACQUIRE)<wanted){
		if(timer_read_milliseconds()>=deadline)return false;
		task_msleep(1);
	}
	return true;
}

static int task_exit_resource_self_test(void){
	exit_resource_state state={0};
	task*worker;
	int code=-1;
	bool installed,closed,detached,before_zombie,joined;
	worker=task_create_kernel_ex(
		"exit-resource",exit_resource_worker,&state,
		TASK_PRIORITY_DEFAULT,false
	);
	if(unlikely(!worker))return ENOMEM;
	state.owner=worker;
	if(unlikely(task_start(worker)!=0)){
		task_free(worker);
		return EIO;
	}
	installed=exit_resource_wait(&state.installed,1);
	closed=installed&&exit_resource_wait(&state.closed,2);
	detached=__atomic_load_n(&state.detached,__ATOMIC_ACQUIRE)==2;
	before_zombie=__atomic_load_n(&state.before_zombie,__ATOMIC_ACQUIRE)==2;
	joined=task_join(worker,&code)==0;
	if(installed&&closed&&detached&&before_zombie&&joined&&code==0){
		log_info("task exit resource selftest passed");
		return 0;
	}
	log_error(
		"task exit resource selftest failed: installed=%d closed=%u detached=%u before-zombie=%u joined=%d code=%d",
		installed,__atomic_load_n(&state.closed,__ATOMIC_ACQUIRE),
		__atomic_load_n(&state.detached,__ATOMIC_ACQUIRE),
		__atomic_load_n(&state.before_zombie,__ATOMIC_ACQUIRE),joined,code
	);
	return EIO;
}

REGISTER_SELFTEST(
	task_exit_resources,"task-exit-resources","sched_selftest",
	"task exit resource lifetime self test",task_exit_resource_self_test,
	SELFTEST_DEFAULT
);
