/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Task allocation and life cycle
 *
 */

#define TAG "task"
#include<assert.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<errno.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/context.h>
#include<kernel/task/task.h>
#include<kernel/security/seccomp.h>
#include<kernel/mm/memory.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/fd.h>
#include<kernel/task/cgroup.h>
#include<kernel/ns/pid.h>
#include<kernel/ns/capable.h>
#include<kernel/security/security.h>
#include<kernel/mm/mempolicy.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/vma.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/task/fs.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include"task.h"
#include"signal/signal-group.h"
#ifdef CONFIG_SCHED_SELFTEST
#include"task-ref-test.h"
#endif

static spinlock pid_lock=spinlock_initiator;
static spinlock task_ref_lock=spinlock_initiator;
static spinlock identity_lock=spinlock_initiator;
static uint64_t last_start_ns;
static uint64_t next_instance=1;

#ifdef CONFIG_SCHED_SELFTEST
static spinlock task_ref_test_lock=spinlock_initiator;
static task_ref_test_hook task_ref_test;
static void*task_ref_test_context;
static unsigned task_ref_test_active;

void task_ref_test_set_hook(task_ref_test_hook hook,void*context){
	uintn_t flags;
	for(;;){
		flags=spinlock_lock_irqsave(&task_ref_test_lock);
		if(!task_ref_test_active){
			task_ref_test=hook;
			task_ref_test_context=context;
			spinlock_unlock_irqrestore(&task_ref_test_lock,flags);
			return;
		}
		spinlock_unlock_irqrestore(&task_ref_test_lock,flags);
		cpu_relax();
	}
}

bool task_ref_test_lock_held(void){
	return spinlock_locked(&task_ref_lock);
}

static void task_ref_test_notify(task*t){
	task_ref_test_hook hook;
	void*context;
	uintn_t flags=spinlock_lock_irqsave(&task_ref_test_lock);
	hook=task_ref_test;
	context=task_ref_test_context;
	if(hook)task_ref_test_active++;
	spinlock_unlock_irqrestore(&task_ref_test_lock,flags);
	if(!hook)return;
	hook(t,context);
	flags=spinlock_lock_irqsave(&task_ref_test_lock);
	task_ref_test_active--;
	spinlock_unlock_irqrestore(&task_ref_test_lock,flags);
}
#else
static void task_ref_test_notify(task*t){
	(void)t;
}
#endif

pid_t task_get_pid(task*t){
	if(unlikely(!t))ERET(EINVAL);
	return t->pid;
}

file*task_get_cwd(task*t){
	return t?fs_context_get_cwd(t->fs):NULL;
}

file*task_get_root(task*t){
	file*root=t?fs_context_get_root(t->fs):NULL;
	if(!root){
		file*global=filesystem_get_root();
		if(global)root=file_ref(global);
	}
	return root;
}

mode_t task_get_umask(task*t){
	return t?fs_context_get_umask(t->fs):0;
}

int task_set_cwd(task*t,file*cwd){
	return t?fs_context_set_cwd(t->fs,cwd):EINVAL;
}

int task_set_root(task*t,file*root){
	return t?fs_context_set_root(t->fs,root):EINVAL;
}

mode_t task_set_umask(task*t,mode_t mask){
	return t?fs_context_set_umask(t->fs,mask):0;
}

fs_context*task_fs_get(task*t){
	fs_context*fs=NULL;
	if(!t)return NULL;
	spinlock_lock(&t->context_lock);
	fs=fs_context_get(t->fs);
	spinlock_unlock(&t->context_lock);
	return fs;
}

int task_fs_install(task*t,fs_context*fs){
	fs_context*old;
	if(!t||!fs)RET(EINVAL);
	spinlock_lock(&t->context_lock);
	old=t->fs;
	t->fs=fs;
	t->context_generation++;
	spinlock_unlock(&t->context_lock);
	fs_context_put(old);
	return 0;
}

pid_t task_assign_pid(void){
	/* PID 1 is reserved for the dedicated userspace init task. */
	static pid_t last=1;
	pid_t use;
	spinlock_lock(&pid_lock);
	use=last+1;
	// pid_t is signed, refuse to wrap into negative values
	if(unlikely(use<=0))use=0;
	else last=use;
	spinlock_unlock(&pid_lock);
	if(unlikely(use<=0))ERET(EAGAIN);
	return use;
}

uint64_t task_start_ns(const task*t){
	return t?t->start_ns:0;
}

uint64_t task_instance(const task*t){
	return t?t->instance:0;
}

uint64_t task_generation(const task*t){
	return t?__atomic_load_n(&t->generation,__ATOMIC_ACQUIRE):0;
}

void task_notify(task_event_kind kind,task*t){
	FOREACH_INITDATA(INITDATA_TASK_OBSERVER,item){
		task_event_fn observer=item.data->value;
		observer(kind,t);
	}
}

void task_note_change(task*t){
	if(!t)return;
	sched_lock_acquire();
	t->generation++;
	sched_lock_release();
	task_notify(TASK_EVENT_CHANGE,t);
}

int task_set_comm(task*t,const char*name,size_t length){
	char*copy,*old;
	if(!t||(!name&&length))RET(EINVAL);
	length=MIN(length,(size_t)TASK_COMM_LEN-1U);
	if(!(copy=malloc(length+1U)))RET(ENOMEM);
	if(length)memcpy(copy,name,length);
	copy[length]=0;
	sched_lock_acquire();
	old=t->name;
	if(old&&!strcmp(old,copy)){
		sched_lock_release();
		free(copy);
		return 0;
	}
	t->name=copy;
	sched_lock_release();
	free(old);
	task_note_change(t);
	return 0;
}

task*task_find_start(pid_t pid,uint64_t start_ns){
	task*t=task_find_get(pid);
	if(!t||t->start_ns!=start_ns){
		task_put(t);
		return NULL;
	}
	return t;
}

bool task_may_read(const task*t,uid_t uid){
	if(!t)return false;
	return uid==t->uid||uid==t->euid||uid==t->suid;
}

static uint64_t task_next_start_ns(uint64_t*instance){
	uint64_t tick=timer_read_tick(),freq=timer_read_freq();
	uint64_t now=freq?tick/freq*1000000000ULL+tick%freq*1000000000ULL/freq:0;
	spinlock_lock(&identity_lock);
	if(now<=last_start_ns)now=last_start_ns+1;
	last_start_ns=now;
	*instance=next_instance++;
	spinlock_unlock(&identity_lock);
	return now;
}

const char*task_state_to_str(task_state st,const char*def){
	switch(st){
		case TASK_RUNNING:     return "running";
		case TASK_UNINTERRUPT: return "uninterruptible";
		case TASK_SLEEP:       return "sleeping";
		case TASK_NEW:         return "new";
		case TASK_READY:       return "ready";
		case TASK_STOPPED:     return "stopped";
		case TASK_ZOMBIE:      return "zombie";
		case TASK_DEAD:        return "dead";
		default:               return def;
	}
}

static task*task_alloc(void){
	task*t;
	// the context must be zeroed, arch_task_switch restores every field
	if(unlikely(!(t=zalloc(sizeof(task)))))EPRET(ENOMEM);
	t->state=TASK_NEW;
	t->start_ns=task_next_start_ns(&t->instance);
	t->generation=1;
	t->refs=1;
	// its first switch in drops the irq_save that switch was taken under
	t->atomic_depth=1;
	t->irq_save_depth=1;
	t->priority=TASK_PRIORITY_DEFAULT;
	t->slice=TASK_SLICE_DEFAULT;
	t->last_cpu=-1;
	t->parent_exit_signal=SIGCHLD;
	// a fresh task is real and effective root, with the whole modeled set
	t->cap_permitted=NS_CAP_FULL;
	t->cap_effective=NS_CAP_FULL;
	t->cap_bounding = NS_CAP_FULL;
	if(unlikely(!(t->fs=fs_context_new(NULL,NULL,TASK_UMASK_DEFAULT)))){
		free(t);
		EPRET(ENOMEM);
	}
	cpumask_fill(&t->affinity);
	cpumask_fill(&t->cpuset_cpus);
	numa_memory_mask(&t->mems_allowed);
	if(nodemask_empty(&t->mems_allowed))nodemask_set(&t->mems_allowed,0);
	t->node_nid=-1;
	// unlimited, but for descriptors, which the table bounds
	for(size_t i=0;i<TASK_RLIMITS;i++)t->rlimits[i]=(struct task_rlimit){UINT64_MAX,UINT64_MAX};
	t->rlimits[TASK_RLIMIT_NOFILE]=(struct task_rlimit){FD_MAX,FD_MAX};
	t->exited=wait_queue_initiator("task-exit");
	t->vfork=wait_queue_initiator("task-vfork");
	t->wait_entries=list_queue_initiator;
	t->wait_entry=wait_queue_entry_initiator;
	spinlock_init(&t->perf_lock);
	spinlock_init(&t->itimer_lock);
	spinlock_init(&t->context_lock);
	spinlock_init(&t->mempolicy_lock);
	spinlock_init(&t->mems_lock);
	t->nsproxy=nsproxy_initial();
	struct security_cred cred=security_cred_read(t);
	int error=security_blob_alloc(SECURITY_BLOB_TASK,&t->security);
	if(!error)error=security_blob_alloc(SECURITY_BLOB_CRED,&cred.security);
	if(!error)error=security_cred_alloc_blank(&cred);
	t->cred_security=cred.security;
	if(!error)error=security_task_alloc(t,task_current());
	if(error){
		task_put(t);
		SETERR(error);
		return NULL;
	}
	return t;
}

task*task_new(void){
	task*t;
	task*cur;
	pid_t pid;
	if(unlikely(!(t=task_alloc())))return NULL;
	if(unlikely((pid=task_assign_pid())<=0)){
		task_put(t);
		EPRET(EAGAIN);
	}
	t->pid=pid;
	t->tgid=pid;
	if(unlikely(!task_group_create(t))){
		fs_context_put(t->fs);
		free(t);
		EPRET(ENOMEM);
	}
	task_notify(TASK_EVENT_CREATE,t);
	cur=task_current();
	if(cur&&!cur->is_idle){
		t->ppid=t->parent_thread=cur->pid;
		t->pgid=cur->pgid?:cur->pid;
		t->sid=cur->sid?:cur->pid;
	}else t->ppid=0,t->pgid=pid,t->sid=pid;
	t->pid_numbers[0].ns=&pid_ns_initial()->ns;
	t->pid_numbers[0].nr=(uint32_t)pid;
	t->tgid_numbers[0].ns=t->pid_numbers[0].ns;
	t->tgid_numbers[0].nr=(uint32_t)pid;
	t->ns_ppid=(uint32_t)t->ppid;
	t->ns_pgid=(uint32_t)t->pgid;
	t->ns_sid=(uint32_t)t->sid;
	return t;
}

task*task_new_idle(void){
	task*t=task_alloc();
	if(t)t->pid=0;
	if(t)t->tgid=0;
	return t;
}

static void task_destroy(task*t){
	/* The scheduler owner is gone, so only a final reference gets here. */
	task*successor=__atomic_exchange_n(
		&t->exec_successor,NULL,__ATOMIC_ACQ_REL);
	PANIC_IF(__atomic_load_n(&t->refs,__ATOMIC_ACQUIRE)!=0,
		"destroying task with %d references",t->refs);
	security_task_free(t);
	struct security_cred cred=security_cred_read(t);
	security_cred_abort(&cred);
	security_blob_free(t->security);
	/*
	 * Per process resources go here rather than in task_exit(), because
	 * task_exit() is still running on this task's own stack and because
	 * both task_join() and the reaper arrive here. Keeping them until the
	 * final short-lived lookup reference is dropped also makes OOM victim
	 * selection safe against a concurrent reap.
	 */
	/* A task that never started has not gone through the reap path. */
	if(t->group)task_group_leave(t);
	if(t->files)fdtable_unref(t->files);
	uintn_t flags=spinlock_lock_irqsave(&t->itimer_lock);
	t->itimer_armed=false;
	t->itimer_interval=0;
	spinlock_unlock_irqrestore(&t->itimer_lock,flags);
	ktimer_cancel(&t->itimer);
	ktimer_disarm(&t->itimer);
	fs_context_put(t->fs);
	nsproxy_put(t->nsproxy);
	cgroup_task_release(t);
	if(t->signals)signal_state_free(t->signals);
	seccomp_filter_put(__atomic_load_n(&t->seccomp,__ATOMIC_ACQUIRE));
	mempolicy_task_release(t);
	if(t->mm)mm_unref(t->mm);
	t->files=NULL,t->fs=NULL,t->mm=NULL,t->signals=NULL;
	if(t->stack)mm_mem_free(t->stack);
	if(t->name)free(t->name);
	if(t->cmdline)free(t->cmdline);
	task_environment_put(t->environ);
	t->stack=NULL,t->name=NULL,t->cmdline=NULL,t->cmdline_len=0;
	t->environ=NULL;
	t->state=TASK_DEAD;
	free(t);
	if(successor)task_put(successor);
}

task*task_get(task*t){
	int refs;
	if(unlikely(!t))return NULL;
	for(;;){
		refs=__atomic_load_n(&t->refs,__ATOMIC_ACQUIRE);
		if(unlikely(refs<=0))return NULL;
		if(__atomic_compare_exchange_n(&t->refs,&refs,refs+1,false,
			__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))break;
	}
	task_ref_test_notify(t);
	return t;
}

enum{
	TASK_REF_WARN_PUT_ZERO=BIT(0),
	TASK_REF_WARN_FREE_ZERO=BIT(1),
	TASK_REF_WARN_FREE_DEAD=BIT(2),
};

static unsigned task_ref_warned;

static void task_ref_warn(unsigned reason,const char*op,task*t,int refs,
	task_state state){
	if(__atomic_fetch_or(&task_ref_warned,reason,__ATOMIC_RELAXED)&reason)return;
	warning("task reference error: %s task=0x%llx refs=%d state=%s",
		op,(unsigned long long)(uintptr_t)t,refs,
		task_state_to_str(state,"invalid"));
}

void task_put(task*t){
	int refs;
	if(unlikely(!t))return;
	for(;;){
		refs=__atomic_load_n(&t->refs,__ATOMIC_ACQUIRE);
		if(unlikely(refs<=0)){
			task_ref_warn(TASK_REF_WARN_PUT_ZERO,"put",t,refs,
				__atomic_load_n(&t->state,__ATOMIC_ACQUIRE));
			return;
		}
		if(__atomic_compare_exchange_n(&t->refs,&refs,refs-1,false,
			__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)){
			if(refs>1)task_ref_test_notify(t);
			if(refs==1)task_destroy(t);
			return;
		}
	}
}

int task_set_oom_score_adj(task*t,int value){
	uintn_t flags;
	if(unlikely(!t||value<OOM_SCORE_ADJ_MIN||value>OOM_SCORE_ADJ_MAX))
		RET(EINVAL);
	flags=spinlock_lock_irqsave(&task_ref_lock);
	if(unlikely(__atomic_load_n(&t->refs,__ATOMIC_ACQUIRE)<=0)){
		spinlock_unlock_irqrestore(&task_ref_lock,flags);
		RET(ESRCH);
	}
	t->oom_score_adj=value;
	spinlock_unlock_irqrestore(&task_ref_lock,flags);
	task_ref_test_notify(t);
	return 0;
}

int task_get_oom_score_adj(task*t,int*out){
	uintn_t flags;
	if(unlikely(!t||!out))RET(EINVAL);
	flags=spinlock_lock_irqsave(&task_ref_lock);
	if(unlikely(__atomic_load_n(&t->refs,__ATOMIC_ACQUIRE)<=0)){
		spinlock_unlock_irqrestore(&task_ref_lock,flags);
		RET(ESRCH);
	}
	*out=t->oom_score_adj;
	spinlock_unlock_irqrestore(&task_ref_lock,flags);
	task_ref_test_notify(t);
	return 0;
}

void task_free(task*t){
	task_state state;
	int refs;
	if(unlikely(!t))return;
	refs=__atomic_load_n(&t->refs,__ATOMIC_ACQUIRE);
	state=__atomic_load_n(&t->state,__ATOMIC_ACQUIRE);
	if(unlikely(refs<=0)){
		task_ref_warn(TASK_REF_WARN_FREE_ZERO,"free",t,refs,state);
		return;
	}
	if(unlikely(state==TASK_DEAD)){
		task_ref_warn(TASK_REF_WARN_FREE_DEAD,"free",t,refs,state);
		return;
	}
	if(WARN_WITH(
		state==TASK_RUNNING||state==TASK_READY,
		"releasing task %s while it is still schedulable",
		t->name?:"(unnamed)"
	))return;
	/*
	 * Freeing a task while a cpu is still running on its stack would pull
	 * the ground out from under that cpu, and the corruption would surface
	 * far away and much later. Both reapers check oncpu before getting
	 * here, so this is the assertion that they really did.
	 */
	PANIC_IF(
		t->oncpu!=NULL,
		"releasing task %"FMT_64" (%s) while it is still on a cpu",
		(int64_t)t->pid,t->name?:"(unnamed)"
	);
	PANIC_IF(
		t->queue_kind!=TASK_QUEUE_NONE||
		t->node.prev!=NULL||t->node.next!=NULL||
		!list_queue_empty(&t->wait_entries),
		"releasing task %"FMT_64" (%s) while it is still on a queue",
		(int64_t)t->pid,t->name?:"(unnamed)"
	);
	/*
	 * The scheduler is done with it. Anything still holding a reference
	 * (a pidfd, a wait snapshot) must see that it is gone rather than
	 * mistake the retained struct for a live task.
	 */
	state=__atomic_exchange_n(&t->state,TASK_DEAD,__ATOMIC_ACQ_REL);
	if(unlikely(state==TASK_DEAD)){
		task_ref_warn(TASK_REF_WARN_FREE_DEAD,"free",t,refs,state);
		return;
	}
	task_put(t);
}

/*
 * arch_task_init_context() and arch_task_init_kernel() are deliberately not
 * given weak fallbacks here: a weak definition in this object would satisfy
 * the reference and stop the linker from ever pulling the arch object out of
 * kernel.a, silently leaving every task with an empty context.
 */

int task_init_kernel(task*task,char*name,runnable_t*entry,void*arg){
	int r;
	if(unlikely(!task||!entry))RET(EINVAL);
	if(unlikely(task->name||task->stack))RET(EBUSY);
	if(unlikely(task->state!=TASK_NEW))RET(EBUSY);
	if(unlikely(!name))name="kthread";
	if(task->stack_len==0)
		task->stack_len=KERNEL_STACK_SIZE;
	if(WARN_WITH(
		task->stack_len%PAGE_SIZE!=0,
		"stack size of task %s misaligned",name
	))RET(EINVAL);
	if(unlikely(!(task->name=strdup(name))))RET(ENOMEM);
	task->stack=mm_mem_alloc_align(PAGE_SIZE,task->stack_len);
	if(unlikely(!task->stack)){
		free(task->name);
		task->name=NULL;
		RET(ENOMEM);
	}
	memset(task->stack,0,task->stack_len);
	// stack grows down, guard the lowest word to catch overflows
	*(uint64_t*)task->stack=TASK_STACK_MAGIC;
	task->scope=TASK_KERN;
	task->flags|=TASK_FLAG_KTHREAD;
	task->mem=NULL;
	task->arg=arg;
	task->entrypoint=entry;
	if(unlikely((r=arch_task_init_kernel(task,name,entry,arg))!=0)){
		mm_mem_free(task->stack);
		free(task->name);
		task->stack=NULL,task->name=NULL;
		RET(r);
	}
	return 0;
}

task*task_create_ex(
	const char*name,
	runnable_t*entry,
	void*arg,
	int priority,
	bool detached
){
	int r;
	task*t;
	if(unlikely(!entry))EPRET(EINVAL);
	if(unlikely(priority<TASK_PRIORITY_HIGHEST))priority=TASK_PRIORITY_HIGHEST;
	if(unlikely(priority>TASK_PRIORITY_LOWEST))priority=TASK_PRIORITY_LOWEST;
	if(unlikely(!(t=task_new())))return NULL;
	t->priority=priority;
	t->detached=detached;
	if(unlikely((r=task_init_kernel(t,(char*)name,entry,arg))!=0)){
		task_free(t);
		EPRET(r);
	}
	return t;
}

/* As Linux's kthreadd: kernel_main, PID 2, is the parent of every other kernel thread. */
#define KERNEL_MAIN_PID 2

task*task_create_kernel_ex(
	const char*name,
	runnable_t*entry,
	void*arg,
	int priority,
	bool detached
){
	task*t=task_create_ex(name,entry,arg,priority,detached);
	/* The kernel runs it, whatever the task whose request created it. */
	if(t)security_task_kernel(t);
	if(t&&t->pid!=KERNEL_MAIN_PID)
		t->ppid=KERNEL_MAIN_PID,t->pgid=t->pid,t->sid=t->pid;
	return t;
}

task*task_create_kernel(const char*name,runnable_t*entry,void*arg){
	return task_create_kernel_ex(name,entry,arg,TASK_PRIORITY_DEFAULT,true);
}

noreturn void task_entry_trampoline(void){
	int ret=0;
	task*t;
	runnable_t*entry;
	t=task_current();
	PANIC_IF(!t,"task trampoline started without a current task");
	log_verbose("task %"FMT_64" (%s) started",(int64_t)t->pid,t->name?:"(unnamed)");
	if(likely((entry=t->entrypoint)))ret=entry(t->arg);
	task_exit(ret);
}
