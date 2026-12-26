/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"user-private.h"
#include"../signal/signal-group.h"
#include<kernel/task/cgroup.h>
#include<kernel/task/handoff.h>
#include<kernel/ns/pid.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/mnt.h>
#include<kernel/ns/capable.h>
#include<kernel/security/security.h>
#include<kernel/task/fs.h>
#include<kernel/task/task-api.h>
#include<kernel/task/pidfd.h>
#include<kernel/mm/vma.h>
#include<kernel/core/log.h>
#include<fcntl.h>
#include<kernel/mm/mempolicy.h>
#include<kernel/security/seccomp.h>

/*
 * Body of a forked child. It resumes from the trap frame its parent was in
 * when it called fork, with its return register already set to 0, so it returns
 * the syscall exactly as the parent does.
 */
static int fork_child_entry(void*arg){
	cpu_context ctx;
	task*t=task_current();
	if(unlikely(!arg))return -EINVAL;
	/* The source lives in this task's kernel stack until the task is reaped. */
	memcpy(&ctx,arg,sizeof(ctx));
	if(unlikely(!t||!t->mm))return -EINVAL;
	/*
	 * Everything below drops to user mode with whatever this context says, so a
	 * corrupted one turns into an unexplained fault at some random address
	 * with nothing to trace it back to. Check it while its provenance is
	 * still obvious.
	 */
	user_context_validate(t,&ctx);
	mm_activate(t->mm);
	/*
	 * This path returns to user mode without going through trap_handler, so the
	 * work that normally happens on the way out has to happen here: a
	 * signal posted to the child before it ever ran would otherwise not be
	 * delivered until its next trap.
	 */
	signal_deliver(&ctx);
	arch_user_return(&ctx);
	return 0;
}

#define CLONE_VFORK          0x00004000UL
#define CLONE_FILES          0x00000400UL
#define CLONE_SIGHAND        0x00000800UL
#define CLONE_SYSVSEM        0x00040000UL
#define CLONE_SETTLS         0x00080000UL
#define CLONE_PARENT_SETTID  0x00100000UL
#define CLONE_CHILD_CLEARTID 0x00200000UL
#define CLONE_CHILD_SETTID   0x01000000UL
#define CLONE_SIGNAL_MASK    0x000000ffUL

static bool vfork_done_ready(void*argument){
	task*child=argument;
	return child&&__atomic_load_n(&child->vfork_exec_done,__ATOMIC_ACQUIRE);
}

static int clone_write_tid(mm_struct*mm,uintn_t at,pid_t pid){
	int32_t value=(int32_t)pid;
	if(unlikely(!mm||!at))RET(EFAULT);
	return mm_copy_to_user(mm,at,&value,sizeof(value));
}

intn_t task_clone(
	uintn_t flags,uintn_t stack,uintn_t parent_tid,
	uintn_t tls,uintn_t child_tid,uintn_t exit_signal,uintn_t pidfd_at
){
	int r,pidfd=-1;
	file*pidfile=NULL;
	char*cmdline;
	task_environment*environ;
	pid_t pid,tgid,reported;
	cgroup_forked forked;
	nsproxy*nsproxy=NULL;
	cpumask_t affinity;
	task*held;
	task*parent=task_current(),*child;
	cpu_context*saved;
	mm_struct*mm=NULL;
	int clone_error=ENOMEM;
	const uintn_t supported=
		CLONE_SIGNAL_MASK|CLONE_VM|CLONE_VFORK|CLONE_FILES|CLONE_SIGHAND|
		CLONE_FS|CLONE_SYSVSEM|
		CLONE_THREAD|CLONE_SETTLS|CLONE_PARENT_SETTID|
		CLONE_CHILD_CLEARTID|CLONE_CHILD_SETTID|
		CLONE_NEWNS|CLONE_NEWCGROUP|CLONE_NEWUTS|CLONE_NEWIPC|
		CLONE_NEWUSER|CLONE_NEWPID|CLONE_NEWNET|CLONE_NEWTIME;
	const uintn_t nsflags=flags&(CLONE_NEWNS|CLONE_NEWCGROUP|CLONE_NEWUTS|
		CLONE_NEWIPC|CLONE_NEWUSER|CLONE_NEWPID|CLONE_NEWNET|CLONE_NEWTIME);
	if(unlikely(!parent||!parent->mm))return -EINVAL;
	if(sched_task_get_affinity(parent,&affinity))return -ESRCH;
	// only a task that is inside a syscall has a frame to duplicate
	if(unlikely(!parent->trap_ctx))return -EINVAL;
	if(unlikely(flags&~supported))return -EINVAL;
	if(unlikely(exit_signal>NSIG))return -EINVAL;
	if(unlikely((r=ns_flags_supported(nsflags))!=0))return -r;
	if(unlikely((flags&CLONE_FS)&&(flags&(CLONE_NEWNS|CLONE_NEWUSER))))return -EINVAL;
	/* There are no SysV semaphore undo lists to share. */
	if(unlikely((flags&CLONE_SYSVSEM)&&(flags&CLONE_NEWIPC)))return -EINVAL;
	/* usersns: namespace-local; clone creates the requested namespaces. */
	if(unlikely(nsflags&&!ns_capable(NULL,NS_CAP_SYS_ADMIN)))return -EPERM;
	if(nsflags&&(r=security_namespace_unshare(nsflags)))return -r;
	if(unlikely((flags&CLONE_NEWTIME)&&(flags&CLONE_VM)))return -EINVAL;
	if(unlikely((flags&CLONE_NEWUSER)&&(flags&(CLONE_THREAD|CLONE_VM))))return -EINVAL;
	if(unlikely(nsflags&&(flags&CLONE_THREAD)))return -EINVAL;
	if(unlikely((flags&CLONE_SIGHAND)&&!(flags&CLONE_VM)))return -EINVAL;
	if(
		unlikely(
			(flags&CLONE_THREAD)&&
			((flags&(CLONE_VM|CLONE_SIGHAND))!=(CLONE_VM|CLONE_SIGHAND))
		)
	)return -EINVAL;
	if(unlikely((flags&CLONE_THREAD)&&(flags&CLONE_SIGNAL_MASK)))return -EINVAL;
	if(unlikely((flags&CLONE_THREAD)&&!stack))return -EINVAL;
#if defined(__x86_64__)
	if((flags&CLONE_SETTLS)&&!arch_task_user_tls_valid(tls))return -EPERM;
#endif
	cmdline=kvmalloc(parent->cmdline_len?:1);
	if(unlikely(!cmdline))return -ENOMEM;
	if(parent->cmdline_len)memcpy(cmdline,parent->cmdline,parent->cmdline_len);
	else cmdline[0]=0;
	environ=task_environment_get(parent->environ);
	if(flags&CLONE_VM)mm=mm_ref(parent->mm);
	else{
		mm=mm_clone(parent->mm);
		if(!mm)clone_error=errno==EAGAIN?EAGAIN:ENOMEM;
	}
	if(unlikely(!mm)){
		kvfree(cmdline);
		task_environment_put(environ);
		return -clone_error;
	}
	child=task_create_ex(parent->name?:"forked",fork_child_entry,NULL,parent->priority,false);
	if(unlikely(!child)){
		kvfree(cmdline);
		task_environment_put(environ);
		mm_unref(mm);
		return -ENOMEM;
	}
	if((r=nsproxy_clone(parent->nsproxy,flags,&nsproxy))!=0){
		task_free(child);
		kvfree(cmdline);
		task_environment_put(environ);
		mm_unref(mm);
		return -r;
	}
	task_nsproxy_install(child,nsproxy);
	if((r=task_pid_ns_assign(child,parent,flags))!=0){
		task_free(child);
		kvfree(cmdline);
		task_environment_put(environ);
		mm_unref(mm);
		return -r;
	}
	{
		pid_namespace*active=pid_ns_active_get(parent);
		reported=(flags&CLONE_THREAD)?
			(int)task_pid_nr(child,active):
			(int)task_tgid_nr(child,active);
		pid_ns_put(active);
		if(reported<=0)reported=child->pid;
	}
	/*
	 * The initial user frame only has to survive until fork_child_entry()
	 * copies it. Keep it in the child's already allocated kernel stack instead
	 * of a separate slab object whose lifetime can become detached from the
	 * task under OOM pressure. The low page is otherwise only a stack-overflow
	 * guard; the running stack grows down from the opposite end.
	 */
	saved=(cpu_context*)((uint8_t*)child->stack+PAGE_SIZE);
	memzero(saved,sizeof(cpu_context));
	memcpy(saved,parent->trap_ctx,CPU_CONTEXT_FRAME_SIZE);
	// this is what makes fork return 0 in the child and a pid in the parent
	user_context_set_fork_result(saved);
	user_context_set_stack(saved,stack);
#if defined(HAVE_cpu_context_riscv)
	if(flags&CLONE_SETTLS)saved->riscv.gregs[4]=tls;
#endif
	child->arg=saved;
	child->mm=mm;
	mm=NULL;
	child->mempolicy=mempolicy_ref(parent->mempolicy);
	cpumask_copy(&child->affinity,&affinity);
	child->cmdline=cmdline,child->cmdline_len=parent->cmdline_len;
	child->environ=environ;
	cmdline=NULL;
	environ=NULL;
	child->scope=TASK_USER;
	child->flags=0;
	child->user_entry=parent->user_entry;
	child->user_stack=stack?:parent->user_stack;
	child->user_tls=(flags&CLONE_SETTLS)?tls:parent->user_tls;
#if defined(__aarch64__)
	if(arch_task_sve_active(parent))arch_task_sve_copy_in(child,parent->sve_p,parent->sve_ffr);
#endif
	child->clear_child_tid=(flags&CLONE_CHILD_CLEARTID)?child_tid:0;
	child->tgid=(flags&CLONE_THREAD)?parent->tgid:child->pid;
	child->parent_exit_signal=(flags&CLONE_THREAD)?-1:(int)exit_signal;
	child->exec_id=parent->exec_id;
	child->parent_exec_id=(flags&CLONE_THREAD)?parent->parent_exec_id:parent->exec_id;
	child->ppid=(flags&CLONE_THREAD)?parent->ppid:parent->tgid;
	child->parent_thread=(flags&CLONE_THREAD)?parent->parent_thread:parent->pid;
	// before the child takes the group and the handlers it has these signals by
	signal_fork_begin(parent,child,!(flags&CLONE_THREAD));
	child->pgid=parent->pgid;
	child->sid=parent->sid;
	if((r=task_creds_copy(child,parent)))goto fail;
	__atomic_store_n(&child->seccomp,
		seccomp_filter_get(__atomic_load_n(&parent->seccomp,__ATOMIC_ACQUIRE)),__ATOMIC_RELEASE);
	if (flags & CLONE_NEWUSER) {
		child->aux_role = AUX_ROLE_NONE;
		child->aux_role_instance = 0;
		child->aux_role_service_uid = 0;
		child->aux_role_service_gid = 0;
		child->aux_role_image = 0;
		child->aux_role_pending = false;
		child->aux_role_grant_admin = false;
		child->aux_role_grant_accessibility = false;
		child->aux_service_grants = 0;
		child->aux_role_pending_grants = 0;
		child->aux_role_unit[0] = 0;
		r=mm_revoke_cred_mappings(child->mm);
		if(r){
			log_warn("credential mapping revoke failed for new user namespace: %s",strerror(r));
			goto fail;
		}
	}
	fs_context_put(child->fs);
	if(flags&CLONE_FS)child->fs=fs_context_get(parent->fs);
	else child->fs=fs_context_clone(parent->fs);
	if(unlikely(!child->fs)){
		r=ENOMEM;
		goto fail;
	}
	if(flags&CLONE_NEWNS){
		mnt_namespace*ns=child->nsproxy&&child->nsproxy->ns[NS_MNT]?
			container_of(child->nsproxy->ns[NS_MNT],mnt_namespace,ns):NULL;
		if(!ns)r=ENOENT;
		else r=mnt_ns_rebind_fs(ns,child->fs);
		if(r){
			goto fail;
		}
	}
	child->sched_policy=parent->sched_policy;
	child->personality=parent->personality;
	/*
	 * The child gets its own table of descriptors pointing at its
	 * parent's open file descriptions, so the two share a position per
	 * open file but close independently.
	 */
	if(flags&CLONE_FILES)child->files=fdtable_ref(parent->files);
	else child->files=fdtable_clone(parent->files);
	if(unlikely(!child->files)){
		r=ENOMEM;
		goto fail;
	}
	/*
	 * Handlers and the blocked mask are inherited; the pending set is not,
	 * because a signal sent to the parent was sent to the parent. One sent to
	 * their group meanwhile is the child's as well, once it is started.
	 */
	if(flags&CLONE_SIGHAND)child->signals=signal_state_share_handlers(parent->signals);
	else child->signals=signal_state_clone(parent->signals);
	if(unlikely(!child->signals)){
		r=ENOMEM;
		goto fail;
	}
	if((flags&CLONE_THREAD)&&task_group_join(child,parent->group)){
		r=EIO;
		goto fail;
	}
	if(flags&CLONE_VM){
		child->signals->alt_sp=child->signals->alt_size=0;
		child->signals->alt_flags=SS_DISABLE;
	}
	if(flags&CLONE_THREAD)child->detached=true;
	/*
	 * Read the pid before starting it. The child is detached, so from the
	 * moment task_start() queues it another cpu may run it to completion
	 * and let the reaper free it; touching child at all after that reads
	 * memory that has been handed back to the allocator.
	 */
	pid=child->pid;
	tgid=child->tgid;
	if(flags&CLONE_PARENT_SETTID){
		r=clone_write_tid(parent->mm,parent_tid,reported);
		if(unlikely(r!=0))goto fail;
	}
	if(flags&CLONE_CHILD_SETTID){
		r=clone_write_tid(child->mm,child_tid,reported);
		if(unlikely(r!=0))goto fail;
	}
	if(pidfd_at){
		if(!(pidfile=pidfd_file_new(task_get(child)))){r=errno?:ENOMEM;goto fail;}
		if((pidfd=fd_reserve(0))<0){r=-pidfd;goto fail;}
		if((r=clone_write_tid(parent->mm,pidfd_at,pidfd))!=0)goto fail;
	}
	// in its parent's control group, before it can run and fork in turn
	cgroup_task_fork(child,parent,&forked);
	// held over the start, for the look at its group once it runs
	held=task_get(child);
	if(unlikely((r=task_start_forked(child,(flags&CLONE_THREAD)?NULL:parent))!=0)){
		task_put(held);
		cgroup_forked_release(&forked);
		r=-r;
		goto fail;
	}
	if(pidfile){
		int installed=fd_install_reserved(pidfd,pidfile,FD_CLOEXEC);
		if(WARN_ON(installed<0)){fd_unreserve(pidfd);file_unref(pidfile);}
		pidfile=NULL;
		pidfd=-1;
	}
	if(held){
		cgroup_task_started(held,parent,&forked);
	}else cgroup_forked_release(&forked);
	/* vfork: the parent resumes once the child execs or exits. */
	if((flags&CLONE_VFORK)&&held)
		(void)sched_handoff_wait_until(&child->vfork,vfork_done_ready,child);
	if(held)task_put(held);
	log_verbose(
		"task %"FMT_64" cloned into %"FMT_64" (tgid %"FMT_64")",
		(int64_t)parent->pid,(int64_t)pid,(int64_t)tgid
	);
	return (intn_t)reported;
fail:
	signal_fork_cancel(parent);
	if(pidfd>=0)fd_unreserve(pidfd);
	if(pidfile)file_unref(pidfile);
	if(mm)mm_unref(mm);
	kvfree(cmdline);
	task_environment_put(environ);
	if(child)task_free(child);
	return r<0?r:-r;
}

intn_t task_fork(void){
	return task_clone(0,0,0,0,0,SIGCHLD,0);
}
