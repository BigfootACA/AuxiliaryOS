/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Regressions for signal, task and namespace review findings.
 */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsfs.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/pid.h>
#include<kernel/task/context.h>
#include<kernel/task/fd.h>
#include<kernel/task/elf_load.h>
#include<kernel/task/exec.h>
#include<kernel/task/signal.h>
#include<kernel/task/sync.h>
#include<kernel/task/syscall.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include "../../task/sched/sched-private.h"
#include<kernel/tests/selftest.h>
#include<platform.h>
#if defined(HAVE_cpu_context_aarch64)
#include"../../task/signal/frame-aarch64.h"
#endif

#undef TAG
#define TAG "review-b10-test"

#define FUTEX_WAIT 0
#define FUTEX_WAKE 1
#define FUTEX_PRIVATE_FLAG 128
#define WAIT_P_ALL 0
#define WAIT_NOHANG 0x01
#define WAIT_EXITED 0x04
#ifndef CLONE_THREAD
#define CLONE_THREAD 0x00010000U
#endif

extern list*sched_tasks;
extern size_t sched_zombie_count;

static unsigned b10_passed;
static unsigned b10_reported;

static int b10_result(const char*name,unsigned failures){
	unsigned checks=b10_passed-b10_reported;
	b10_reported=b10_passed;
	log_info("%s: %u checks, %u failures",name,checks,failures);
	return failures?EIO:0;
}

static bool b10_task_state(task*t,enum task_state state){
	bool matches;
	sched_lock_acquire();
	matches=t&&t->state==state;
	sched_lock_release();
	return matches;
}

static bool b10_wait_state(task*t,enum task_state state){
	selftest_wait_loop_state("task reaches its expected scheduler state","expected_state=%u matches=0",(unsigned)state){
		if(b10_task_state(t,state))return true;
		task_msleep(1);
	}
}

#if defined(HAVE_cpu_context_aarch64)
static int b10_pstate_test(void){
	cpu_context ctx={0};
	uint64_t invalid=0x00000000003017d0ULL;
	unsigned failures=0;
	ctx.arch=ARCH_ARM64;
	ctx.arm64.spsr=invalid;
	signal_context_enter(&ctx,0x400000,SIGUSR1,0x410000,0x410100);
	if((ctx.arm64.spsr&0x1f)!=0){
		failures++;
		log_error("FAIL: rt_sigreturn forces an AArch64 EL0t signal context");
	}else b10_passed++;
	if((ctx.arm64.spsr&(0x3c0ULL|(1ULL<<20)|(1ULL<<21)))!=0){
		failures++;
		log_error("FAIL: rt_sigreturn clears DAIF, IL and SS in the signal context");
	}else b10_passed++;
	return b10_result("pstate review regression",failures);
}
#endif

static int b10_pid_clone_test(void){
	nsproxy*initial=NULL,*pending=NULL,*thread=NULL,*process=NULL,*invalid=NULL;
	unsigned failures=0;
	int error=0;
	initial=nsproxy_initial();
	if(!initial||nsproxy_prepare(initial,CLONE_NEWPID,&pending)||!pending){
		error=EIO;
		goto out;
	}
	if(nsproxy_clone(initial,CLONE_VM|CLONE_THREAD,&thread)||!thread){
		error=EIO;
		goto out;
	}
	if(thread->ns[NS_PID]!=initial->ns[NS_PID]){
		failures++;
		log_error("FAIL: CLONE_THREAD does not stay in its active PID namespace");
	}else b10_passed++;
	if(thread->pid_for_children!=initial->pid_for_children){
		failures++;
		log_error("FAIL: CLONE_THREAD loses the PID namespace for its children");
	}else b10_passed++;
	if(nsproxy_clone(pending,CLONE_VM,&process)||!process){
		error=EIO;
		goto out;
	}
	if(process->ns[NS_PID]!=pending->pid_for_children){
		failures++;
		log_error("FAIL: a CLONE_VM process skips the pending PID namespace");
	}else b10_passed++;
	if(process->pid_for_children!=pending->pid_for_children){
		failures++;
		log_error("FAIL: a CLONE_VM process loses its pending PID namespace");
	}else b10_passed++;
	if(nsproxy_clone(pending,CLONE_VM|CLONE_THREAD,&invalid)!=EINVAL||invalid){
		failures++;
		log_error("FAIL: a thread joins a process with a pending PID namespace");
	}else b10_passed++;
out:
	nsproxy_put(invalid);
	nsproxy_put(process);
	nsproxy_put(thread);
	nsproxy_put(pending);
	nsproxy_put(initial);
	return error?:b10_result("PID namespace clone selection",failures);
}

static int b10_pid_ref_test(void){
	nsproxy*initial=NULL,*child=NULL;
	ns_common*pidns;
	unsigned failures=0;
	int error=0;
	initial=nsproxy_initial();
	if(!initial||nsproxy_clone(initial,CLONE_NEWPID,&child)||!child){
		error=EIO;
		goto out;
	}
	pidns=child->ns[NS_PID];
	if(!pidns||pidns!=child->pid_for_children||pidns->refs!=2){
		failures++;
		log_error("FAIL: CLONE_NEWPID keeps one namespace reference per owner");
	}else b10_passed++;
out:
	nsproxy_put(child);
	nsproxy_put(initial);
	return error?:b10_result("PID namespace clone references",failures);
}

static int b10_pid_ns_pointer_test(void){
	task*subject=NULL;
	uint32_t value;
	unsigned failures=0;
	if(!(subject=task_new()))return ENOMEM;
	value=task_tgid_nr_ns_common(subject,(ns_common*)1);
	if(value){
		failures++;
		log_error("FAIL: a stale namespace pointer is dereferenced");
	}else b10_passed++;
	value=task_tgid_nr_ns_common(subject,subject->tgid_numbers[0].ns);
	if(value!=(uint32_t)subject->tgid){
		failures++;
		log_error("FAIL: namespace pointer matching misses a live number");
	}else b10_passed++;
	task_free(subject);
	return b10_result("PID namespace pointer matching",failures);
}

static int b10_pid_depth_test(void){
	ns_common*objects[PID_NS_MAX+1];
	ns_common*parent=ns_initial(NS_PID);
	unsigned created=0,failures=0;
	int error=0,r;
	for(unsigned i=0;i<ARRAY_SIZE(objects);i++){
		objects[i]=NULL;
		if((r=ns_create(NS_PID,parent,ns_initial(NS_USER),&objects[i]))==0){
			parent=objects[i];
			created++;
			continue;
		}
		error=r;
		break;
	}
	if(created!=PID_NS_MAX-1U||error!=ENOSPC){
		failures++;
		log_error("FAIL: PID namespace depth is limited before pid_chain overflows");
	}else b10_passed++;
	for(unsigned i=created;i>0;i--)ns_put(objects[i-1]);
	return b10_result("PID namespace depth",failures);
}

static int b10_time_clone_test(void){
	nsproxy*initial=NULL,*pending=NULL,*child=NULL;
	unsigned failures=0;
	int error=0;
	initial=nsproxy_initial();
	if(!initial||nsproxy_prepare(initial,CLONE_NEWTIME,&pending)||!pending){
		error=EIO;
		goto out;
	}
	if(nsproxy_clone(pending,CLONE_NEWTIME,&child)||!child){
		error=EIO;
		goto out;
	}
	if(child->ns[NS_TIME]==pending->time_for_children||
		child->ns[NS_TIME]!=child->time_for_children){
		failures++;
		log_error("FAIL: clone(CLONE_NEWTIME) creates and enters a new time namespace");
	}else b10_passed++;
out:
	nsproxy_put(child);
	nsproxy_put(pending);
	nsproxy_put(initial);
	return error?:b10_result("time namespace cloning",failures);
}

static int b10_pid_ns_ref_test(void){
	nsproxy*base=nsproxy_initial(),*proxy=NULL;
	task*subject=NULL;
	pid_namespace*ns;
	unsigned failures=0;
	if(!base||nsproxy_clone(base,CLONE_NEWPID,&proxy)||!proxy||
		!(subject=task_new())){
		failures++;
		log_error("FAIL: cannot create the PID namespace reference fixture");
		goto out;
	}
	task_nsproxy_install(subject,proxy);
	proxy=NULL;
	ns=pid_ns_active_get(subject);
	if(!ns||ns->ns.refs!=3){
		failures++;
		log_error("FAIL: pid_ns_active_get returns a referenced namespace");
	}else b10_passed++;
	task_nsproxy_install(subject,nsproxy_initial());
	if(!ns||ns->ns.refs!=1){
		failures++;
		log_error("FAIL: the namespace reference outlives the task's proxy");
	}else b10_passed++;
	pid_ns_put(ns);
out:
	nsproxy_put(proxy);
	if(subject)task_free(subject);
	nsproxy_put(base);
	return b10_result("PID namespace active reference",failures);
}

typedef struct b10_setpgid_state{
	completion done;
}b10_setpgid_state;

static int b10_setpgid_worker(void*argument){
	b10_setpgid_state*state=argument;
	(void)wait_for_completion(&state->done);
	return 0;
}

static int b10_setpgid_test(void){
	b10_setpgid_state state={0};
	task*subject=NULL;
	task*current=task_current();
	pid_t saved_sid;
	bool started=false;
	unsigned failures=0;
	int result,code;
	if(!current)return EIO;
	completion_init(&state.done,"b10-setpgid-done");
	subject=task_create_kernel_ex("b10-setpgid",b10_setpgid_worker,&state,
		TASK_PRIORITY_DEFAULT,false);
	if(!subject)return ENOMEM;
	subject->ppid=current->pid;
	saved_sid=current->sid;
	subject->sid=subject->pid;
	current->sid=subject->sid;
	if(task_start(subject)){
		current->sid=saved_sid;
		failures++;
		log_error("FAIL: cannot start the setpgid target");
		goto out;
	}
	started=true;
	result=(int)syscall_dispatch(SYS_setpgid,subject->pid,subject->pid,0,0,0,0);
	if(result!=-EPERM){
		failures++;
		log_error("FAIL: setpgid returns %d for a session leader",result);
	}else b10_passed++;
	current->sid=saved_sid;
	subject->sid=current->sid;
	subject->pgid=subject->pid;
	result=(int)syscall_dispatch(
		SYS_setpgid,0x7fffff00,0x7fffff00,0,0,0,0
	);
	if(result!=-ESRCH){
		failures++;
		log_error("FAIL: setpgid returns %d for a missing process",result);
	}else b10_passed++;
	result=(int)syscall_dispatch(
		SYS_setpgid,subject->pid,0x7fffff00,0,0,0,0
	);
	if(result!=-EPERM){
		failures++;
		log_error("FAIL: setpgid returns %d for a missing group",result);
	}else b10_passed++;
out:
	current->sid=saved_sid;
	complete(&state.done);
	if(started)task_join(subject,&code);
	else if(subject)task_free(subject);
	return b10_result("setpgid syscall errors",failures);
}

typedef struct b10_stop_state{
	completion ready;
	completion proceed;
	completion done;
	volatile bool returned;
}b10_stop_state;

static int b10_stop_worker(void*argument){
	b10_stop_state*state=argument;
	complete(&state->ready);
	if(wait_for_completion(&state->proceed))return EIO;
	task_stop_current(SIGSTOP);
	__atomic_store_n(&state->returned,true,__ATOMIC_RELEASE);
	complete(&state->done);
	return 0;
}

static int b10_sigcont_test(void){
	b10_stop_state state={0};
	task*worker;
	int code=-1,joined;
	unsigned failures=0;
	completion_init(&state.ready,"b10-stop-ready");
	completion_init(&state.proceed,"b10-stop-proceed");
	completion_init(&state.done,"b10-stop-done");
	worker=task_create_kernel_ex("b10-sigcont",b10_stop_worker,&state,
		TASK_PRIORITY_DEFAULT,false);
	if(!worker)return ENOMEM;
	worker->signals=signal_state_new();
	if(!worker->signals||task_start(worker)){
		task_free(worker);
		return EIO;
	}
	if(selftest_wait_completion(&state.ready)){
		failures++;
		log_error("FAIL: SIGCONT worker did not start");
		goto cleanup;
	}
	signal_send(worker,SIGCONT,SI_KERNEL,0);
	complete(&state.proceed);
	if(selftest_wait_completion(&state.done)){
		failures++;
		log_error("FAIL: SIGCONT is not retained until the stop is delivered");
		signal_send(worker,SIGCONT,SI_KERNEL,0);
	}
cleanup:
	complete(&state.proceed);
	joined=task_join(worker,&code);
	if(joined||code||!__atomic_load_n(&state.returned,__ATOMIC_ACQUIRE)){
		failures++;
		log_error("FAIL: SIGCONT worker did not complete");
	}else b10_passed++;
	return b10_result("SIGCONT and stop ordering",failures);
}

typedef struct b10_exit_state{
	completion ready;
	volatile bool allow_exit;
	volatile bool stop_sibling;
}b10_exit_state;

static int b10_group_leader(void*argument){
	b10_exit_state*state=argument;
	log_debug("b10 group leader entered");
	while(!__atomic_load_n(&state->allow_exit,__ATOMIC_ACQUIRE))task_msleep(1);
	log_debug("b10 group leader exits");
	return 0;
}

static int b10_group_sibling(void*argument){
	b10_exit_state*state=argument;
	complete(&state->ready);
	while(!__atomic_load_n(&state->stop_sibling,__ATOMIC_ACQUIRE))task_msleep(1);
	return 0;
}

static int b10_kill_pid_test(void){
	b10_exit_state state={0};
	task*leader,*sibling;
	bool leader_started=false,sibling_started=false;
	int result,code;
	unsigned failures=0;
	completion_init(&state.ready,"b10-kill-ready");
	leader=task_create_kernel_ex("b10-kill-leader",b10_group_leader,&state,
		TASK_PRIORITY_DEFAULT,false);
	sibling=task_create_kernel_ex("b10-kill-sibling",b10_group_sibling,&state,
		TASK_PRIORITY_DEFAULT,false);
	if(!leader||!sibling){
		if(leader)task_free(leader);
		if(sibling)task_free(sibling);
		return ENOMEM;
	}
	leader->signals=signal_state_new();
	sibling->signals=signal_state_new();
	if(!leader->signals||!sibling->signals){
		task_free(leader);
		if(sibling->signals)signal_state_free(sibling->signals);
		task_free(sibling);
		return ENOMEM;
	}
	sibling->tgid=leader->tgid;
	sibling->detached=false;
	if(task_start(leader)){
		failures++;
		log_error("FAIL: cannot start the process-directed kill fixture");
		goto cleanup;
	}
	leader_started=true;
	if(task_start(sibling)){
		failures++;
		log_error("FAIL: cannot start the process-directed kill sibling");
		goto cleanup;
	}
	sibling_started=true;
	__atomic_store_n(&state.allow_exit,true,__ATOMIC_RELEASE);
	if(selftest_wait_completion(&state.ready)||
		!b10_wait_state(leader,TASK_ZOMBIE)){
		failures++;
		log_error("FAIL: process leader did not become a zombie");
		goto cleanup;
	}
	result=(int)syscall_dispatch(SYS_kill,(uintn_t)leader->tgid,SIGUSR1,0,0,0,0);
	if(result!=0){
		failures++;
		log_error("FAIL: kill by pid reaches a live thread after the leader exits");
	}else b10_passed++;
cleanup:
	__atomic_store_n(&state.allow_exit,true,__ATOMIC_RELEASE);
	__atomic_store_n(&state.stop_sibling,true,__ATOMIC_RELEASE);
	if(sibling_started){
		task_join(sibling,&code);
	}else task_free(sibling);
	if(leader_started)task_join(leader,&code);
	else task_free(leader);
	return b10_result("process-directed kill",failures);
}

typedef struct b10_waitid_state{
	completion done;
	int result;
}b10_waitid_state;

static int b10_waitid_worker(void*argument){
	b10_waitid_state*state=argument;
	state->result=(int)task_waitid(WAIT_P_ALL,0,NULL,WAIT_EXITED);
	complete(&state->done);
	return 0;
}

static int b10_waitid_test(void){
	b10_exit_state exit_state={0};
	b10_waitid_state wait_state={0};
	task*leader,*sibling,*waiter;
	bool leader_started=false,sibling_started=false,waiter_started=false;
	int code;
	unsigned failures=0;
	completion_init(&exit_state.ready,"b10-waitid-ready");
	completion_init(&wait_state.done,"b10-waitid-done");
	waiter=task_create_kernel_ex("b10-waitid",b10_waitid_worker,&wait_state,
		TASK_PRIORITY_DEFAULT,false);
	leader=task_create_kernel_ex("b10-waitid-leader",b10_group_leader,&exit_state,
		TASK_PRIORITY_DEFAULT,false);
	sibling=task_create_kernel_ex("b10-waitid-sibling",b10_group_sibling,&exit_state,
		TASK_PRIORITY_DEFAULT,false);
	if(!waiter||!leader||!sibling){
		failures++;
		log_error("FAIL: cannot create waitid fixtures");
		goto out;
	}
	waiter->signals=signal_state_new();
	leader->signals=signal_state_new();
	sibling->signals=signal_state_new();
	if(!waiter->signals||!leader->signals||!sibling->signals){
		failures++;
		log_error("FAIL: cannot allocate waitid signal state");
		goto out;
	}
	leader->ppid=waiter->tgid;
	sibling->tgid=leader->tgid;
	sibling->detached=false;
	if(task_start(leader)){
		failures++;
		log_error("FAIL: cannot start waitid children");
		goto out;
	}
	leader_started=true;
	if(task_start(sibling)){
		failures++;
		log_error("FAIL: cannot start the waitid sibling");
		goto out;
	}
	sibling_started=true;
	__atomic_store_n(&exit_state.allow_exit,true,__ATOMIC_RELEASE);
	if(selftest_wait_completion(&exit_state.ready)||
		!b10_wait_state(leader,TASK_ZOMBIE)){
		failures++;
		log_error("FAIL: waitid child leader did not become a zombie");
		goto out;
	}
	if(task_start(waiter)){
		failures++;
		log_error("FAIL: cannot start waitid caller");
		goto out;
	}
	waiter_started=true;
	b10_wait_state(waiter,TASK_SLEEP);
	signal_send(waiter,SIGKILL,SI_KERNEL,0);
	if(selftest_wait_completion(&wait_state.done)){
		failures++;
		log_error("FAIL: waitid does not sleep or react to a signal while threads remain");
		signal_send(sibling,SIGKILL,SI_KERNEL,0);
		selftest_wait_completion(&wait_state.done);
	}
	if(wait_state.result!=-EINTR){
		failures++;
		log_error("FAIL: waitid returns EINTR when the caller is killed");
	}else b10_passed++;
out:
	__atomic_store_n(&exit_state.allow_exit,true,__ATOMIC_RELEASE);
	__atomic_store_n(&exit_state.stop_sibling,true,__ATOMIC_RELEASE);
	if(waiter_started){
		task_join(waiter,&code);
		if(wait_state.result==0)leader=NULL;
	}else if(waiter)task_free(waiter);
	if(sibling_started)task_join(sibling,&code);
	else if(sibling)task_free(sibling);
	if(leader){
		if(leader_started)task_join(leader,&code);
		else task_free(leader);
	}
	return b10_result("waitid zombie group",failures);
}

typedef struct b10_waitid_collect_state{
	completion done;
	struct k_siginfo info;
	int nohang_result;
	int result;
}b10_waitid_collect_state;

static int b10_waitid_collect_worker(void*argument){
	b10_waitid_collect_state*state=argument;
	state->nohang_result=(int)task_waitid(
		WAIT_P_ALL,0,NULL,WAIT_EXITED|WAIT_NOHANG
	);
	state->result=(int)task_waitid(
		WAIT_P_ALL,0,&state->info,WAIT_EXITED
	);
	complete(&state->done);
	return 0;
}

static int b10_waitid_collect_test(void){
	b10_exit_state exit_state={0};
	b10_waitid_collect_state wait_state={0};
	task*leader,*sibling,*collector;
	pid_t leader_pid;
	bool leader_started=false,sibling_started=false;
	bool collector_started=false,leader_reaped=false;
	int code;
	unsigned failures=0;
	completion_init(&exit_state.ready,"b10-waitid-collect-ready");
	completion_init(&wait_state.done,"b10-waitid-collect-done");
	collector=task_create_kernel_ex(
		"b10-waitid-collect",b10_waitid_collect_worker,&wait_state,
		TASK_PRIORITY_DEFAULT,false
	);
	leader=task_create_kernel_ex(
		"b10-waitid-collect-leader",b10_group_leader,&exit_state,
		TASK_PRIORITY_DEFAULT,false
	);
	sibling=task_create_kernel_ex(
		"b10-waitid-collect-sibling",b10_group_sibling,&exit_state,
		TASK_PRIORITY_DEFAULT,false
	);
	if(!collector||!leader||!sibling){
		failures++;
		log_error("FAIL: cannot create waitid collection fixtures");
		goto out;
	}
	collector->signals=signal_state_new();
	leader->signals=signal_state_new();
	sibling->signals=signal_state_new();
	if(!collector->signals||!leader->signals||!sibling->signals){
		failures++;
		log_error("FAIL: cannot allocate waitid collection signal state");
		goto out;
	}
	leader_pid=leader->pid;
	leader->ppid=collector->tgid;
	sibling->tgid=leader->tgid;
	sibling->detached=false;
	if(task_start(leader)){
		failures++;
		log_error("FAIL: cannot start the waitid collection leader");
		goto out;
	}
	leader_started=true;
	if(task_start(sibling)){
		failures++;
		log_error("FAIL: cannot start the waitid collection sibling");
		goto out;
	}
	sibling_started=true;
	__atomic_store_n(&exit_state.allow_exit,true,__ATOMIC_RELEASE);
	if(selftest_wait_completion(&exit_state.ready)||
		!b10_wait_state(leader,TASK_ZOMBIE)){
		failures++;
		log_error("FAIL: waitid collection leader did not become a zombie");
		goto out;
	}
	if(task_start(collector)){
		failures++;
		log_error("FAIL: cannot start the waitid collector");
		goto out;
	}
	collector_started=true;
	b10_wait_state(collector,TASK_SLEEP);
	uintn_t flags=spinlock_lock_irqsave(&wait_state.done.lock);
	bool early=wait_state.done.all||wait_state.done.done;
	spinlock_unlock_irqrestore(&wait_state.done.lock,flags);
	if(early){
		failures++;
		log_error("FAIL: waitid returns %d while a zombie leader still has a thread",
			wait_state.result);
	}else b10_passed++;
	if(wait_state.nohang_result){
		failures++;
		log_error("FAIL: waitid WNOHANG reports a group with a live thread");
	}else b10_passed++;
	__atomic_store_n(&exit_state.stop_sibling,true,__ATOMIC_RELEASE);
	if(selftest_wait_completion(&wait_state.done)){
		failures++;
		log_error("FAIL: waitid does not collect after the final thread exits");
	}else if(wait_state.result||wait_state.info.child.si_pid!=leader_pid){
		failures++;
		log_error("FAIL: waitid returned %d and reported %d instead of %d",
			wait_state.result,wait_state.info.child.si_pid,(int)leader_pid);
	}else{
		leader_reaped=true;
		b10_passed++;
	}
out:
	__atomic_store_n(&exit_state.allow_exit,true,__ATOMIC_RELEASE);
	__atomic_store_n(&exit_state.stop_sibling,true,__ATOMIC_RELEASE);
	if(collector_started)task_join(collector,&code);
	else if(collector)task_free(collector);
	if(leader_reaped)leader=NULL;
	if(sibling_started)task_join(sibling,&code);
	else if(sibling)task_free(sibling);
	if(leader){
		if(leader_started)task_join(leader,&code);
		else task_free(leader);
	}
	return b10_result("waitid group collection",failures);
}

typedef struct b10_waitid_nohang_state{
	completion done;
	completion cleared;
	task*fake;
	pid_t fake_pid;
	struct k_siginfo info;
	int result;
	bool reaped;
}b10_waitid_nohang_state;

static int b10_waitid_clear_worker(void*argument){
	b10_waitid_nohang_state*state=argument;
	task_msleep(20);
	__atomic_store_n(&state->fake->oncpu,NULL,__ATOMIC_RELEASE);
	complete(&state->cleared);
	return 0;
}

static int b10_waitid_nohang_worker(void*argument){
	b10_waitid_nohang_state*state=argument;
	state->result=(int)task_waitid(
		WAIT_P_ALL,0,&state->info,WAIT_EXITED|WAIT_NOHANG
	);
	state->reaped=state->info.child.si_pid==state->fake_pid;
	complete(&state->done);
	return 0;
}

static int b10_waitid_nohang_test(void){
	b10_waitid_nohang_state state={0};
	task*waiter=NULL,*clearer=NULL;
	cpumask_t online;
	bool waiter_started=false,clearer_started=false,fake_linked=false;
	int code;
	unsigned failures=0;
	numa_cpu_mask(&online);
	if(cpumask_weight(&online)<=1)
		return b10_result("waitid WNOHANG on a zombie CPU owner (UP skipped)",0);
	completion_init(&state.done,"b10-waitid-nohang-done");
	completion_init(&state.cleared,"b10-waitid-nohang-cleared");
	state.fake=task_new();
	waiter=task_create_kernel_ex(
		"b10-waitid-nohang",b10_waitid_nohang_worker,&state,
		TASK_PRIORITY_DEFAULT,false
	);
	clearer=task_create_kernel_ex(
		"b10-waitid-nohang-clear",b10_waitid_clear_worker,&state,
		TASK_PRIORITY_HIGHEST,false
	);
	if(!state.fake||!waiter||!clearer){
		failures++;
		log_error("FAIL: cannot create the waitid WNOHANG fixtures");
		goto out;
	}
	waiter->signals=signal_state_new();
	if(!waiter->signals){
		failures++;
		log_error("FAIL: cannot allocate waitid WNOHANG signal state");
		goto out;
	}
	state.fake->signals=signal_state_new();
	if(!state.fake->signals){
		failures++;
		log_error("FAIL: cannot allocate the zombie signal state");
		goto out;
	}
	state.fake_pid=state.fake->pid;
	state.fake->ppid=waiter->tgid;
	state.fake->state=TASK_ZOMBIE;
	state.fake->oncpu=(struct cpu*)1;
	sched_lock_acquire();
	list_obj_add(&sched_tasks,&state.fake->all);
	sched_task_index_add_locked(state.fake);
	__atomic_add_fetch(&sched_zombie_count,1,__ATOMIC_RELEASE);
	sched_lock_release();
	fake_linked=true;
	if(task_start(clearer)){
		failures++;
		log_error("FAIL: cannot start the waitid WNOHANG clear worker");
		goto out;
	}
	clearer_started=true;
	if(task_start(waiter)){
		failures++;
		log_error("FAIL: cannot start the waitid WNOHANG caller");
		goto out;
	}
	waiter_started=true;
	if(selftest_wait_completion(&state.done)){
		failures++;
		log_error("FAIL: waitid WNOHANG waits for a zombie still on a CPU");
	}else if(state.result||!state.reaped){
		failures++;
		log_error("FAIL: waitid WNOHANG skips a reapable zombie on a CPU");
	}else b10_passed++;
out:
	if(waiter_started)task_join(waiter,&code);
	else if(waiter)task_free(waiter);
	if(clearer_started)task_join(clearer,&code);
	else if(clearer)task_free(clearer);
	if(fake_linked&&!state.reaped){
		sched_lock_acquire();
		sched_task_index_remove_locked(state.fake);
		list_obj_strip(&sched_tasks,&state.fake->all);
		__atomic_sub_fetch(&sched_zombie_count,1,__ATOMIC_RELEASE);
		sched_lock_release();
		task_free(state.fake);
	}
	return b10_result("waitid WNOHANG on a zombie CPU owner",failures);
}

typedef struct b10_futex_state{
	mm_struct*mm;
	uintn_t address;
	int result;
}b10_futex_state;

static bool b10_wait_futex(task*t){
	selftest_wait_loop("futex waiter enters its queue or exits"){
		sched_lock_acquire();
		bool waiting=t->state==TASK_SLEEP&&t->waiting&&t->waiting->name&&
			!strcmp(t->waiting->name,"futex");
		bool ended=t->state==TASK_ZOMBIE;
		sched_lock_release();
		if(waiting||ended)return waiting;
		task_msleep(1);
	}
}

static int b10_futex_worker(void*argument){
	b10_futex_state*state=argument;
	task*current=task_current();
	if(!current||!state->mm)return EINVAL;
	current->mm=mm_ref(state->mm);
	if(!current->mm)return ENOMEM;
	state->result=(int)syscall_dispatch(
		SYS_futex,state->address,FUTEX_WAIT,0,0,0,0
	);
	current->mm=NULL;
	mm_unref(state->mm);
	return 0;
}

static int b10_futex_waker(void*argument){
	b10_futex_state*state=argument;
	task*current=task_current();
	if(!current||!state->mm)return EINVAL;
	mm_struct*saved=current->mm;
	current->mm=mm_ref(state->mm);
	if(!current->mm){current->mm=saved;return ENOMEM;}
	state->result=(int)syscall_dispatch(
		SYS_futex,state->address,FUTEX_WAKE,1,0,0,0
	);
	current->mm=saved;
	mm_unref(state->mm);
	return 0;
}

static int b10_futex_test(void){
	b10_futex_state waiter={0},waker={0};
	task*waiter_task=NULL,*waker_task=NULL;
	bool waiter_started=false,waker_started=false;
	file*backing=NULL;
	int32_t zero=0;
	int code;
	unsigned failures=0;
	if(shmem_file_create("b10-futex",PAGE_SIZE*2,FILE_READ|FILE_WRITE,&backing))
		return ENOMEM;
	waiter.mm=mm_new();
	waker.mm=mm_new();
	waiter.address=0x3c000000;
	waker.address=0x3c100000;
	if(!waiter.mm||!waker.mm||
		mm_map_area(waiter.mm,waiter.address,PAGE_SIZE*2,
			VM_READ|VM_WRITE,VM_SHARED,backing,0)||
		mm_map_area(waker.mm,waker.address,PAGE_SIZE*2,
			VM_READ|VM_WRITE,VM_SHARED,backing,0)){
		failures++;
		log_error("FAIL: cannot create shared futex mappings");
		goto out;
	}
	if(mm_write_user(waiter.mm,waiter.address,&zero,sizeof(zero))){
		failures++;
		log_error("FAIL: cannot populate the shared futex word");
		goto out;
	}
	waiter_task=task_create_kernel_ex("b10-futex-wait",b10_futex_worker,&waiter,
		TASK_PRIORITY_DEFAULT,false);
	waker_task=task_create_kernel_ex("b10-futex-wake",b10_futex_waker,&waker,
		TASK_PRIORITY_DEFAULT,false);
	if(!waiter_task||!waker_task||task_start(waiter_task)){
		failures++;
		log_error("FAIL: cannot start shared futex workers");
		goto out;
	}
	waiter_started=true;
	if(!b10_wait_futex(waiter_task)){
		failures++;
		log_error("FAIL: shared futex waiter never entered its queue");
		goto out;
	}
	if(task_start(waker_task)){
		failures++;
		log_error("FAIL: cannot start the shared futex waker");
		goto out;
	}
	waker_started=true;
	task_join(waiter_task,&code);
	waiter_task=NULL;
	waiter_started=false;
	task_join(waker_task,&code);
	waker_task=NULL;
	waker_started=false;
	if(waiter.result!=0||waker.result!=1){
		failures++;
		log_error("FAIL: a shared futex key matches across address spaces");
	}else b10_passed++;
out:
	if(waiter_task){
		if(waiter_started){
			b10_futex_state release=waiter;
			(void)b10_futex_waker(&release);
			selftest_task_join(waiter_task,&code);
		}else task_free(waiter_task);
	}
	if(waker_task){
		if(waker_started)task_join(waker_task,&code);
		else task_free(waker_task);
	}
	mm_unref(waiter.mm);
	mm_unref(waker.mm);
	file_unref(backing);
	return b10_result("shared futex keys",failures);
}

static int b10_tmpfs_futex_file(filesystem**fs,file**root,file**out_file){
	filesystem*fresh=NULL;
	file*dir=NULL,*handle=NULL;
	void*page;
	int r=ENOMEM;
	if(!fs||!root||!out_file)return EINVAL;
	*fs=NULL,*root=NULL,*out_file=NULL;
	if(!(fresh=filesystem_new())||!(dir=file_new()))goto out;
	dir->fs=fresh;
	dir->type=FILE_FOLDER;
	dir->flags=FILE_READ;
	fresh->anonymous=true;
	fresh->drv=fs_driver_lookup("tmpfs");
	if(!fresh->drv){
		r=ENODEV;
		goto out;
	}
	if((r=fresh->drv->fs_mount(fresh,dir)))goto out;
	if((r=file_create(dir,&handle,"futex",FILE_RW,0600)))goto out;
	if(!(page=zalloc(PAGE_SIZE))){
		r=ENOMEM;
		goto out;
	}
	r=file_pwrite(handle,0,page,PAGE_SIZE);
	free(page);
	if(r)goto out;
	*fs=fresh,*root=dir,*out_file=handle;
	return 0;
out:
	file_unref(handle);
	file_unref(dir);
	return r;
}

static int b10_futex_identity_test(void){
	b10_futex_state waiter={0},waker={0};
	task*waiter_task=NULL,*waker_task=NULL;
	bool waiter_started=false,waker_started=false;
	filesystem*first_fs=NULL,*second_fs=NULL;
	file*first_root=NULL,*second_root=NULL;
	file*first_file=NULL,*second_file=NULL;
	int32_t zero=0;
	int code,r;
	unsigned failures=0;
	r=b10_tmpfs_futex_file(&first_fs,&first_root,&first_file);
	if(!r)r=b10_tmpfs_futex_file(&second_fs,&second_root,&second_file);
	if(r){
		failures++;
		log_error("FAIL: cannot create two tmpfs futex files: %d",r);
		goto out;
	}
	if(first_file->ino!=second_file->ino){
		failures++;
		log_error("FAIL: the two filesystem fixtures do not share an inode number");
		goto out;
	}
	waiter.mm=mm_new();
	waker.mm=mm_new();
	waiter.address=0x3d000000;
	waker.address=0x3d100000;
	if(!waiter.mm||!waker.mm||
		mm_map_area(waiter.mm,waiter.address,PAGE_SIZE,
			VM_READ|VM_WRITE,VM_SHARED,first_file,0)||
		mm_map_area(waker.mm,waker.address,PAGE_SIZE,
			VM_READ|VM_WRITE,VM_SHARED,second_file,0)){
		failures++;
		log_error("FAIL: cannot map the two tmpfs futex files");
		goto out;
	}
	if(mm_write_user(waiter.mm,waiter.address,&zero,sizeof(zero))){
		failures++;
		log_error("FAIL: cannot populate the tmpfs futex word");
		goto out;
	}
	waiter_task=task_create_kernel_ex(
		"b10-futex-identity-wait",b10_futex_worker,&waiter,
		TASK_PRIORITY_DEFAULT,false
	);
	waker_task=task_create_kernel_ex(
		"b10-futex-identity-wake",b10_futex_waker,&waker,
		TASK_PRIORITY_DEFAULT,false
	);
	if(!waiter_task||!waker_task||task_start(waiter_task)){
		failures++;
		log_error("FAIL: cannot start the tmpfs futex workers");
		goto out;
	}
	waiter_started=true;
	if(!b10_wait_futex(waiter_task)){
		failures++;
		log_error("FAIL: identity futex waiter never entered its queue");
		goto out;
	}
	if(task_start(waker_task)){
		failures++;
		log_error("FAIL: cannot start the tmpfs futex waker");
		goto out;
	}
	waker_started=true;
	task_join(waker_task,&code);
	waker_task=NULL;
	waker_started=false;
	b10_futex_state release=waiter;
	int released=b10_futex_waker(&release);
	selftest_task_join(waiter_task,&code);
	waiter_task=NULL;
	waiter_started=false;
	if(waiter.result||waker.result||released||release.result!=1){
		failures++;
		log_error("FAIL: equal inode numbers on different filesystems share a futex");
	}else b10_passed++;
out:
	if(waiter_task){
		if(waiter_started){
			b10_futex_state release=waiter;
			(void)b10_futex_waker(&release);
			selftest_task_join(waiter_task,&code);
		}else task_free(waiter_task);
	}
	if(waker_task){
		if(waker_started)task_join(waker_task,&code);
		else task_free(waker_task);
	}
	mm_unref(waiter.mm);
	mm_unref(waker.mm);
	file_unref(first_file);
	file_unref(second_file);
	file_unref(first_root);
	file_unref(second_root);
	(void)first_fs;
	(void)second_fs;
	return b10_result("futex filesystem identity",failures);
}

static int b10_setns_test(void){
	task*current=task_current();
	mm_struct*old_mm;
	fd_table*old_files;
	fd_table*files=NULL;
	mm_struct*mm=NULL;
	file*handle=NULL,*held=NULL;
	int fd=-1,result;
	unsigned before,after,failures=0;
	if(!current)return EIO;
	old_mm=current->mm;
	old_files=current->files;
	mm=mm_new();
	files=fdtable_new();
	if(!mm||!files||nsfs_file_open(ns_initial(NS_UTS),&handle)){
		failures++;
		log_error("FAIL: cannot create setns fixtures");
		goto out;
	}
	current->mm=mm;
	current->files=files;
	fd=fd_install(handle,0,0);
	handle=NULL;
	if(fd<0||!(held=fd_get(fd))){
		failures++;
		log_error("FAIL: cannot install an nsfs descriptor");
		goto out;
	}
	before=held->fd_refs;
	result=(int)syscall_dispatch(SYS_setns,(uintn_t)fd,CLONE_NEWPID,0,0,0,0);
	after=held->fd_refs;
	if(result!=-EINVAL){
		failures++;
		log_error("FAIL: setns rejects a mismatched namespace type");
	}else b10_passed++;
	if(after!=before){
		failures++;
		log_error("FAIL: setns releases the in-flight descriptor reference");
		while(after>before){file_fd_unref(held);after--;}
	}else b10_passed++;
out:
	if(held)file_unref(held);
	if(handle)file_unref(handle);
	if(current&&current->files==files&&fd>=0)fd_close(fd);
	if(current){current->mm=old_mm;current->files=old_files;}
	if(files)fdtable_unref(files);
	if(mm)mm_unref(mm);
	return b10_result("setns descriptor reference",failures);
}

static int b10_read_u32(const char*path,uint32_t*value){
	file*fo=NULL;
	int r;
	if((r=file_open(NULL,&fo,path,FILE_READ))!=0)return r;
	r=file_pread(fo,0,value,sizeof(*value));
	file_unref(fo);
	return r;
}

static void b10_remove_file(const char*path){
	file*fo=NULL;
	if(file_open(NULL,&fo,path,FILE_READ)==0){
		(void)file_remove(fo);
		file_unref(fo);
	}
}

static int b10_exec_tid_test(void){
	char*argv[]={"/usr/bin/ktest","--exec-clear-tid-parent",NULL};
	char*envp[]={"PATH=/usr/bin",NULL};
	task*child=NULL;
	uint32_t old=0,new=0;
	int code=-1,r;
	unsigned failures=0;
	child=user_task_create_args("b10-exec-tid",argv[0],argv,envp);
	if(!child||task_start(child)){
		if(child)user_task_discard(child);
		return ENOMEM;
	}
	if(task_join(child,&code)){
		failures++;
		log_error("FAIL: exec clear_child_tid probe did not finish");
		goto out;
	}
	if(code){
		failures++;
		log_error("FAIL: exec clear_child_tid probe exited with %d",code);
		goto out;
	}
	if((r=b10_read_u32("/tmp/b10-exec-tid-old",&old))!=0){
		failures++;
		log_error("FAIL: cannot read the old clear_child_tid backing: %d",r);
	}else if(old!=0){
		failures++;
		log_error("FAIL: exec clears clear_child_tid in the old address space");
	}else b10_passed++;
	if((r=b10_read_u32("/tmp/b10-exec-tid-new",&new))!=0){
		failures++;
		log_error("FAIL: cannot read the new clear_child_tid backing: %d",r);
	}else if(new!=0x13579bdfU){
		failures++;
		log_error("FAIL: clear_child_tid does not survive into the new image");
	}else b10_passed++;
out:
	b10_remove_file("/tmp/b10-exec-tid-old");
	b10_remove_file("/tmp/b10-exec-tid-new");
	return b10_result("exec clear_child_tid",failures);
}

static int b10_pid_orphan_test(void){
	char*argv[]={"/usr/bin/ktest","--pid-orphan-probe",NULL};
	char*envp[]={"PATH=/usr/bin",NULL};
	task*child=NULL;
	int code=-1;
	unsigned failures=0;
	child=user_task_create_args("b10-pid-orphan",argv[0],argv,envp);
	if(!child||task_start(child)){
		if(child)user_task_discard(child);
		return ENOMEM;
	}
	if(task_join(child,&code)||code){
		failures++;
		log_error("FAIL: PID namespace orphan is handed to its namespace init");
	}else b10_passed++;
	return b10_result("PID namespace orphan reparenting",failures);
}

static int b10_pid_exit_worker(void*argument){
	(void)argument;
	return 0;
}

static int b10_pid_stale_reparent_test(void){
	task*parent=NULL,*zombie=NULL,*reaper=NULL;
	bool parent_started=false,zombie_linked=false,reaper_linked=false;
	int code=-1,joined;
	unsigned failures=0;
	parent=task_create_kernel_ex("b10-pid-stale-parent",b10_pid_exit_worker,NULL,
		TASK_PRIORITY_DEFAULT,false);
	if(!parent)return ENOMEM;
	zombie=task_new();
	reaper=task_new();
	if(!zombie||!reaper||!(zombie->signals=signal_state_new())){
		failures++;
		log_error("FAIL: cannot create stale PID namespace fixtures");
		goto out;
	}
	zombie->ppid=parent->tgid;
	zombie->pid_numbers[0].ns=(ns_common*)1;
	zombie->state=TASK_ZOMBIE;
	reaper->pid=1;
	reaper->tgid=1;
	reaper->state=TASK_SLEEP;
	reaper->pid_numbers[0].ns=&pid_ns_initial()->ns;
	reaper->pid_numbers[0].nr=1;
	reaper->tgid_numbers[0].ns=reaper->pid_numbers[0].ns;
	reaper->tgid_numbers[0].nr=1;
	sched_lock_acquire();
	list_obj_add(&sched_tasks,&zombie->all);
	sched_task_index_add_locked(zombie);
	zombie_linked=true;
	list_obj_add(&sched_tasks,&reaper->all);
	sched_task_index_add_locked(reaper);
	reaper_linked=true;
	__atomic_add_fetch(&sched_zombie_count,1,__ATOMIC_RELEASE);
	sched_lock_release();
	if(task_start(parent)){
		failures++;
		log_error("FAIL: cannot start the stale PID namespace parent");
		goto out;
	}
	parent_started=true;
	joined=task_join(parent,&code);
	parent=NULL;
	parent_started=false;
	if(joined||code){
		failures++;
		log_error("FAIL: stale PID namespace parent did not exit cleanly");
	}else if(zombie->ns_ppid){
		failures++;
		log_error("FAIL: stale PID namespace supplied a parent number");
	}else b10_passed++;
out:
	if(parent){
		if(parent_started)task_join(parent,&code);
		else task_free(parent);
	}
	if(zombie_linked){
		sched_lock_acquire();
		sched_task_index_remove_locked(zombie);
		list_obj_strip(&sched_tasks,&zombie->all);
		if(likely(__atomic_load_n(&sched_zombie_count,__ATOMIC_RELAXED)>0))
			__atomic_sub_fetch(&sched_zombie_count,1,__ATOMIC_RELEASE);
		sched_lock_release();
	}
	if(reaper_linked){
		sched_lock_acquire();
		sched_task_index_remove_locked(reaper);
		list_obj_strip(&sched_tasks,&reaper->all);
		sched_lock_release();
	}
	task_free(zombie);
	task_free(reaper);
	return b10_result("stale PID namespace reparenting",failures);
}

static int b10_pid_ppid_test(void){
	char*argv[]={"/usr/bin/ktest","--pid-ppid-probe",NULL};
	char*envp[]={"PATH=/usr/bin",NULL};
	task*child=NULL;
	int code=-1;
	unsigned failures=0;
	child=user_task_create_args("b10-pid-ppid",argv[0],argv,envp);
	if(!child||task_start(child)){
		if(child)user_task_discard(child);
		return ENOMEM;
	}
	if(task_join(child,&code)||code){
		failures++;
		log_error("FAIL: PID namespace init reports a host parent after reparenting");
	}else b10_passed++;
	return b10_result("PID namespace init parent",failures);
}

static int b10_random_failure_test(void){
	elf_aux_info aux={0};
	mm_struct*mm=mm_new();
	uintn_t sp=0;
	int result;
	unsigned failures=0;
	if(!mm)return ENOMEM;
	elf_test_fail_random(true);
	result=elf_setup_stack_args(mm,&sp,NULL,NULL,&aux);
	elf_test_fail_random(false);
	if(result==0||sp){
		failures++;
		log_error("FAIL: exec fails instead of inventing AT_RANDOM bytes");
	}else b10_passed++;
	mm_unref(mm);
	return b10_result("AT_RANDOM failure handling",failures);
}

#if defined(CONFIG_MM_SELFTEST)&&defined(ARCH_VMAP_SHARED)
extern void mm_test_set_no_runs(task*t);

/* A program the kernel starts may get as many as one that another starts, and no more. */
static unsigned exec_argument_create_test(char**strings,unsigned count){
	enum{BYTES=4096,FULL=EXEC_ARG_BYTES_MAX/BYTES};
	char*argv[FULL+1]={0},*word=malloc(BYTES);
	unsigned failures=0;
	task*t=NULL;
	int result=ENOMEM;
	if(strings){
		mm_test_set_no_runs(task_current());
		errno=0;
		t=user_task_create_args("many-arguments","/bin/true",strings,NULL);
		result=errno;
		mm_test_set_no_runs(NULL);
	}
	if(!t){
		failures++;
		log_error("FAIL: a program is made with %u arguments in fragmented memory: %s",count,strerror(result));
	}else{
		(void)user_task_discard(t);
		b10_passed++;
	}
	t=NULL,result=ENOMEM;
	if(word){
		/* With its pointer each takes just BYTES, so the last NULL is what is too much. */
		memset(word,'x',BYTES);
		word[BYTES-sizeof(char*)-1]=0;
		for(unsigned i=0;i<FULL;i++)argv[i]=word;
		errno=0;
		t=user_task_create_args("many-arguments","/bin/true",argv,NULL);
		result=errno;
	}
	if(t||result!=E2BIG){
		failures++;
		log_error("FAIL: a program is not made with more than exec takes: %s",strerror(result));
	}else b10_passed++;
	if(t)(void)user_task_discard(t);
	free(word);
	return failures;
}

/* A command line of many pages is read whole, from its object and from procfs. */
static unsigned long_command_line_test(void){
	enum{BYTES=100000};
	task*self=task_current();
	char path[64],*line=kvmalloc(BYTES),*got=kvmalloc(BYTES+PAGE_SIZE),*saved;
	size_t saved_length,length=0;
	const void*blob=NULL,*data;
	unsigned failures=0;
	file*source=NULL;
	int result=ENOMEM,status=0;
	ipcbus_writer w;
	if(!line||!got){
		kvfree(line),kvfree(got);
		log_error("FAIL: the long command line fixture starts");
		return 1;
	}
	for(size_t i=0;i<BYTES;i++)line[i]=(char)('a'+i%23);
	sched_lock_acquire();
	saved=self->cmdline,saved_length=self->cmdline_len;
	self->cmdline=line,self->cmdline_len=BYTES;
	sched_lock_release();
	mm_test_set_no_runs(self);
	snprintf(path,sizeof(path),"/kernel/task/%d",(int)self->pid);
	/* A property is of 64 KiB at most, the answer to Snapshot is not. */
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"CommandLine");
	ipcbus_write_key(&w,"start_ns");ipcbus_write_int(&w,(int64_t)task_start_ns(self));
	ipcbus_write_map_end(&w);
	result=ipcbus_writer_finish(&w,&data,&length);
	if(!result)result=ipcbus_kconn_call(NULL,path,"Snapshot",data,length,got,BYTES+PAGE_SIZE,&length,&status,1000);
	ipcbus_writer_fini(&w);
	if(!result&&status<0)result=-status;
	if(!result)blob=ipcbus_view_blob(ipcbus_view_root(got,length,NULL),&length);
	if(!blob||length!=BYTES||memcmp(blob,line,BYTES)){
		failures++;
		log_error("FAIL: the task object has all of a long command line: %s",strerror(result));
	}else b10_passed++;
	snprintf(path,sizeof(path),"/proc/%d/cmdline",(int)self->pid);
	length=0;
	memzero(got,BYTES);
	result=file_open(NULL,&source,path,FILE_READ);
	if(!result)result=file_read(source,got,BYTES+PAGE_SIZE,&length);
	if(result||length!=BYTES||memcmp(got,line,BYTES)){
		failures++;
		log_error("FAIL: procfs has all of a long command line: %s",strerror(result));
	}else b10_passed++;
	if(source)file_unref(source);
	mm_test_set_no_runs(NULL);
	sched_lock_acquire();
	self->cmdline=saved,self->cmdline_len=saved_length;
	sched_lock_release();
	kvfree(line),kvfree(got);
	return failures;
}

/* Many arguments need more than a page to be put on the stack, but no pages side by side. */
static int exec_argument_test(void){
	enum{COUNT=3000};
	elf_aux_info aux={0};
	char**strings=malloc((COUNT+1)*sizeof(*strings));
	mm_struct*mm=mm_new();
	uintn_t sp=0,argc=0;
	int result=ENOMEM;
	unsigned failures=0;
	if(strings&&mm){
		for(unsigned i=0;i<COUNT;i++)strings[i]="word";
		strings[COUNT]=NULL;
		mm_test_set_no_runs(task_current());
		result=elf_setup_stack_args(mm,&sp,strings,strings,&aux);
		mm_test_set_no_runs(NULL);
		if(!result)result=mm_copy_from_user(mm,&argc,sp,sizeof(argc));
	}
	if(result||argc!=COUNT){
		failures++;
		log_error("FAIL: many arguments are put on the stack in fragmented memory: %s",strerror(result));
	}else b10_passed++;
	if(mm)mm_unref(mm);
	failures+=exec_argument_create_test(strings,COUNT);
	free(strings);
	failures+=long_command_line_test();
	return b10_result("many arguments",failures);
}
REGISTER_DRIVER_SELFTEST(exec_arguments,"exec-arguments",
	"many arguments do not need pages side by side",exec_argument_test,SELFTEST_DEFAULT);
#endif

REGISTER_DRIVER_SELFTEST(b10_waitid,"review-b10-waitid",
	"waitid exits only after a zombie process loses its threads",b10_waitid_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_waitid_collect,"review-b10-waitid-collect",
	"waitid reaps a zombie after its last thread exits",b10_waitid_collect_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_waitid_nohang,"review-b10-waitid-nohang",
	"waitid WNOHANG does not skip a zombie still on a CPU",b10_waitid_nohang_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_pid_clone,"review-b10-pid-clone",
	"PID namespace clone selection and references",b10_pid_clone_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_pid_ref,"review-b10-pid-ref",
	"CLONE_NEWPID reference ownership",b10_pid_ref_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_pid_ns_pointer,"review-b10-pid-ns-pointer",
	"PID namespace numbers match stored pointers without dereferencing them",b10_pid_ns_pointer_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_pid_depth,"review-b10-pid-depth",
	"bounded PID namespace depth",b10_pid_depth_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_time_clone,"review-b10-time-clone",
	"clone(CLONE_NEWTIME) enters a new time namespace",b10_time_clone_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_pid_ns_ref,"review-b10-pid-ns-ref",
	"active PID namespace lookups return a stable reference",b10_pid_ns_ref_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_kill_pid,"review-b10-kill-pid",
	"process-directed kill after leader exit",b10_kill_pid_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_futex,"review-b10-futex",
	"shared futex keys cross address spaces",b10_futex_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_futex_identity,"review-b10-futex-identity",
	"shared futex keys include filesystem identity",b10_futex_identity_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_setns,"review-b10-setns",
	"setns balances in-flight descriptor references",b10_setns_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_exec_tid,"review-b10-exec-tid",
	"exec clears clear_child_tid in the replaced address space",b10_exec_tid_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_pid_orphan,"review-b10-pid-orphan",
	"PID namespace orphans go to their namespace init",b10_pid_orphan_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_pid_stale_reparent,"review-b10-pid-stale-reparent",
	"stale zombie PID namespace pointers are compared, not dereferenced",b10_pid_stale_reparent_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_pid_ppid,"review-b10-pid-ppid",
	"PID namespace init reports no parent outside its namespace",b10_pid_ppid_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_random_failure,"review-b10-random-failure",
	"AT_RANDOM generation failure aborts exec",b10_random_failure_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_setpgid,"review-b10-setpgid",
	"setpgid session and process-group checks",b10_setpgid_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(b10_sigcont,"review-b10-sigcont",
	"SIGCONT cancels a stop delivered later",b10_sigcont_test,SELFTEST_DEFAULT);
#if defined(HAVE_cpu_context_aarch64)
REGISTER_DRIVER_SELFTEST(b10_pstate,"review-b10-pstate",
	"signal frames cannot restore AArch32 or masked PSTATE",b10_pstate_test,SELFTEST_DEFAULT);
#endif
