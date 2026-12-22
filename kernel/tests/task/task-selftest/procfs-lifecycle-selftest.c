/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "procfs-lifecycle"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/mm/vma.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/signal.h>
#include<kernel/ns/pid.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include"../../../fs/procfs/procfs/procfs-private.h"

typedef struct procfs_lifecycle_race{
	task*target;
	mm_struct*first;
	mm_struct*second;
	volatile unsigned stop;
	volatile unsigned reads;
	volatile unsigned failures;
}procfs_lifecycle_race;

static int procfs_lifecycle_worker(void*argument){
	procfs_lifecycle_race*race=argument;
	task*current=task_current();
	for(unsigned i=0;i<256;i++){
		mm_struct*replacement=(i&1)?race->second:race->first;
		mm_struct*old;
		if(!current)return EINVAL;
		(void)task_set_umask(current,(mode_t)(i&0777));
		if(current->signals){
			(void)signal_send(current,SIGUSR1,SI_KERNEL,0);
			signal_state_exec(current->signals);
		}
		sched_lock_acquire();
		old=current->mm;
		current->mm=mm_ref(replacement);
		current->mm_releasing=false;
		sched_lock_release();
		if(old)mm_unref(old);
		task_yield();
	}
	return 0;
}

static int procfs_lifecycle_reader(void*argument){
	procfs_lifecycle_race*race=argument;
	proc_node node={0};
	text_buffer text={0};
	node.kind=PROC_PID_STAT;
	node.pid=task_get_pid(race->target);
	node.task=task_get(race->target);
	node.pid_ns=pid_ns_active_get(race->target);
	if(!node.task||!node.pid_ns){
		if(node.task)task_put(node.task);
		pid_ns_put(node.pid_ns);
		return ENOMEM;
	}
	while(!__atomic_load_n(&race->stop,__ATOMIC_ACQUIRE)){
		int result;
		text.len=0;
		result=build_task_text(&text,&node);
		if(result&&result!=ESRCH)
			__atomic_add_fetch(&race->failures,1,__ATOMIC_RELAXED);
		__atomic_add_fetch(&race->reads,1,__ATOMIC_RELAXED);
		task_yield();
	}
	free(text.data);
	task_put(node.task);
	pid_ns_put(node.pid_ns);
	return 0;
}

static int procfs_lifecycle_selftest(void){
	procfs_lifecycle_race race={0};
	task*reader=NULL;
	task*held=NULL;
	bool reader_started=false,target_started=false;
	int target_code,reader_code;
	int result=0;
	race.first=mm_new();
	race.second=mm_new();
	race.target=task_create_kernel_ex("procfs-lifecycle",procfs_lifecycle_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	reader=task_create_kernel_ex("procfs-stat-reader",procfs_lifecycle_reader,
		&race,TASK_PRIORITY_DEFAULT,false);
	if(!race.first||!race.second||!race.target||!reader){
		if(race.target)task_free(race.target);
		if(reader)task_free(reader);
		if(race.first)mm_unref(race.first);
		if(race.second)mm_unref(race.second);
		return ENOMEM;
	}
	held=task_get(race.target);
	if(!held){
		task_free(race.target);
		task_free(reader);
		mm_unref(race.first),mm_unref(race.second);
		return ESRCH;
	}
	race.target->signals=signal_state_new();
	if(!race.target->signals){
		task_free(race.target);
		task_free(reader);
		task_put(held);
		mm_unref(race.first),mm_unref(race.second);
		return ENOMEM;
	}
	sched_lock_acquire();
	race.target->mm=mm_ref(race.first);
	sched_lock_release();
	if(task_start(reader)==0)reader_started=true;
	if(reader_started&&task_start(race.target)==0)target_started=true;
	if(!reader_started||!target_started){
		__atomic_store_n(&race.stop,1,__ATOMIC_RELEASE);
		if(reader_started)task_join(reader,&reader_code);
		else task_free(reader);
		if(target_started)task_join(race.target,&target_code);
		else task_free(race.target);
		task_put(held);
		mm_unref(race.first),mm_unref(race.second);
		return EIO;
	}
	if(task_join(race.target,&target_code)!=0||target_code!=0)result=EIO;
	__atomic_store_n(&race.stop,1,__ATOMIC_RELEASE);
	if(task_join(reader,&reader_code)!=0||reader_code!=0)result=EIO;
	if(!__atomic_load_n(&race.reads,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&race.failures,__ATOMIC_ACQUIRE))result=EIO;
	task_put(held);
	mm_unref(race.first),mm_unref(race.second);
	return result;
}

REGISTER_DRIVER_SELFTEST(procfs_lifecycle,"procfs-lifecycle",
	"proc stat signal/fs and authorized-mm lifecycle races",
	procfs_lifecycle_selftest,SELFTEST_DEFAULT);
