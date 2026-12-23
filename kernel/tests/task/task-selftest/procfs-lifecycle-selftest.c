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
#include<kernel/task/sync.h>
#include<kernel/task/signal.h>
#include<kernel/ns/pid.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include"../../../fs/procfs/procfs/procfs-private.h"
#include"../../../task/signal/signal-group.h"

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

typedef struct procfs_group_exec_state{
	volatile unsigned leader_ready;
	volatile unsigned release;
}procfs_group_exec_state;

static int procfs_group_exec_leader(void*argument){
	procfs_group_exec_state*state=argument;
	__atomic_store_n(&state->leader_ready,1,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&state->release,__ATOMIC_ACQUIRE)){
		// a kernel thread has no way back to user mode to be ended on
		if(signal_pending_fatal(task_current()))task_exit_signal(SIGKILL);
		task_msleep(1);
	}
	return 0;
}

static int procfs_group_exec_worker(void*argument){
	(void)argument;
	task_exec_kill_threads(task_current());
	return 0;
}

static int procfs_group_reap_selftest(void){
	procfs_group_exec_state exec={0};
	task*target=NULL,*held=NULL,*leader=NULL,*worker=NULL,*pending=NULL,*sibling=NULL;
	bool leader_started=false,worker_started=false;
	int code,result=0;
	/* A held task reference must keep the reaped group's backing object alive. */
	target=task_create_kernel_ex("procfs-group-target",procfs_group_exec_leader,
		&exec,TASK_PRIORITY_DEFAULT,false);
	if(!target||!(target->signals=signal_state_new())){
		if(target)task_free(target);
		return ENOMEM;
	}
	held=task_get(target);
	if(!held||task_start(target)!=0){
		if(held)task_put(held);
		task_free(target);
		return EIO;
	}
	for(unsigned i=0;i<1000&&!__atomic_load_n(&exec.leader_ready,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	__atomic_store_n(&exec.release,1,__ATOMIC_RELEASE);
	if(!__atomic_load_n(&exec.leader_ready,__ATOMIC_ACQUIRE))result=EIO;
	if(selftest_task_join(target,&code)||code!=0)result=EIO;
	if(result==0){
		task_info_snapshot info;
		if(task_info_get_task(held,&info)!=0||info.thread_count||
			task_thread_count(held)!=0||signal_send_process(held,SIGUSR1,SI_KERNEL,0)!=0)
			result=EIO;
	}
	task_put(held),held=NULL;
	/* Exec leader replacement must retain the old leader group ref safely. */
	memzero(&exec,sizeof(exec));
	leader=task_create_kernel_ex("procfs-group-leader",procfs_group_exec_leader,
		&exec,TASK_PRIORITY_DEFAULT,false);
	worker=task_create_kernel_ex("procfs-group-worker",procfs_group_exec_worker,
		NULL,TASK_PRIORITY_DEFAULT,false);
	if(!leader||!worker||!(leader->signals=signal_state_new())||
		!(worker->signals=signal_state_new())||task_group_join(worker,leader->group)){
		if(leader)task_free(leader);
		if(worker)task_free(worker);
		return result?:ENOMEM;
	}
	worker->tgid=leader->tgid;
	held=task_get(leader);
	if(!held||task_start(leader)!=0){
		if(held)task_put(held);
		task_free(leader);
		task_free(worker);
		return result?:EIO;
	}
	leader_started=true;
	for(unsigned i=0;i<1000&&!__atomic_load_n(&exec.leader_ready,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	if(!__atomic_load_n(&exec.leader_ready,__ATOMIC_ACQUIRE)||task_start(worker)!=0)
		result=EIO;
	else worker_started=true;
	if(worker_started&&(selftest_task_join(worker,&code)||code!=0))result=EIO;
	__atomic_store_n(&exec.release,1,__ATOMIC_RELEASE);
	if(leader_started&&!worker_started&&selftest_task_join(leader,&code))result=EIO;
	if(leader_started&&held&&task_group_member_count(held)!=0)result=EIO;
	if(held){
		if(signal_send_process(held,SIGUSR1,SI_KERNEL,0)!=0)result=EIO;
		task_put(held);
		held=NULL;
	}
	if(!worker_started)task_free(worker);
	/* An unstarted task still owns its group ref until task_destroy(). */
	pending=task_create_kernel_ex("procfs-group-pending",procfs_group_exec_leader,
		&exec,TASK_PRIORITY_DEFAULT,false);
	sibling=task_create_kernel_ex("procfs-group-sibling",procfs_group_exec_leader,
		&exec,TASK_PRIORITY_DEFAULT,false);
	if(!pending||!sibling||task_group_join(sibling,pending->group))result=ENOMEM;
	else{
		task_free(pending),pending=NULL;
		if(!sibling->group||task_group_member_count(sibling)!=1)result=EIO;
	}
	if(pending)task_free(pending);
	if(sibling)task_free(sibling);
	return result;
}

static int procfs_mount_namespace_selftest(void){
	procfs_group_exec_state state={0};
	task*target=task_create_kernel_ex(
		"procfs-mounts-target",procfs_group_exec_leader,
		&state,TASK_PRIORITY_DEFAULT,false
	);
	task*current=task_current();
	text_buffer text={0};
	uid_t uid,euid,suid;
	uint64_t caps;
	int code,result=0;
	if(!target||!current){
		if(target)task_free(target);
		return ENOMEM;
	}
	target->uid=target->euid=target->suid=1234;
	if(task_start(target)!=0){
		task_free(target);
		return EIO;
	}
	for(unsigned i=0;i<1000&&!__atomic_load_n(&state.leader_ready,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	if(!__atomic_load_n(&state.leader_ready,__ATOMIC_ACQUIRE))result=EIO;
	uid=current->uid,euid=current->euid,suid=current->suid;
	caps=current->cap_effective;
	current->uid=current->euid=current->suid=4321;
	current->cap_effective=0;
	if(!result&&build_task_mounts(&text,false,target)!=0)result=EIO;
	free(text.data);
	current->uid=uid,current->euid=euid,current->suid=suid;
	current->cap_effective=caps;
	__atomic_store_n(&state.release,1,__ATOMIC_RELEASE);
	if(selftest_task_join(target,&code)||code!=0)result=EIO;
	return result;
}

REGISTER_DRIVER_SELFTEST(procfs_lifecycle,"procfs-lifecycle",
	"proc stat signal/fs and authorized-mm lifecycle races",
	procfs_lifecycle_selftest,SELFTEST_DEFAULT);

REGISTER_DRIVER_SELFTEST(procfs_group_reap,"procfs-group-reap",
	"procfs task-group lifetime through reap and exec leader replacement",
	procfs_group_reap_selftest,SELFTEST_DEFAULT);

REGISTER_DRIVER_SELFTEST(procfs_mount_namespace,"procfs-mount-namespace",
	"procfs mounts allow same-namespace readers without ptrace access",
	procfs_mount_namespace_selftest,SELFTEST_DEFAULT);
