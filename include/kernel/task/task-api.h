/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_TASK_API_H
#define _KERNEL_TASK_API_H

#include<kernel/task/task.h>
#include<kernel/core/initdata.h>
#include<kernel/task/ptrace.h>

#ifdef __cplusplus
extern "C"{
#endif

#if defined(HAVE_bool)&&defined(HAVE_size_t)&&defined(HAVE_uint64_t)&&defined(HAVE_pid_t)
extern task*task_new(void);
extern void task_free(task*t);
extern task*task_get(task*t);
extern void task_put(task*t);
extern task*task_current(void);
extern void sched_request_resched(void);
extern pid_t task_get_pid(task*t);
extern struct file*task_get_cwd(task*t);
extern struct file*task_get_root(task*t);
extern mode_t task_get_umask(task*t);
extern int task_set_cwd(task*t,struct file*cwd);
extern int task_set_root(task*t,struct file*root);
extern mode_t task_set_umask(task*t,mode_t mask);
extern struct fs_context*task_fs_get(task*t);
extern int task_fs_install(task*t,struct fs_context*fs);
extern const char*task_state_to_str(task_state st,const char*def);

#if defined(HAVE_runnable_t)
extern int task_init_kernel(task*task,char*name,runnable_t*entry,void*arg);
extern task*task_create_kernel(const char*name,runnable_t*entry,void*arg);
/* A kernel thread, a child of kernel_main in a session of its own. */
extern task*task_create_kernel_ex(
	const char*name,runnable_t*entry,void*arg,int priority,bool detached
);
/* A task that becomes a user process: the caller stays its parent. */
extern task*task_create_ex(
	const char*name,runnable_t*entry,void*arg,int priority,bool detached
);
extern int arch_task_init_kernel(task*task,char*name,runnable_t*entry,void*arg);
#endif

#if defined(HAVE_pid_t)
// kernel/task/syscall/creds.c: a new task's ids are its parent's
extern int task_creds_copy(task*child,const task*parent);
extern void task_aux_role_install(task *t, uint8_t role, const char *unit, bool grant_admin);
// whether t's effective group, or one of its supplementary groups, is gid
extern bool task_in_group(const task*t,gid_t gid);
extern task*task_find(pid_t pid);
extern task*task_find_get(pid_t pid);
/* The task with that pid and start identity, referenced, NULL if stale. */
extern task*task_find_start(pid_t pid,uint64_t start_ns);
extern uint64_t task_start_ns(const task*t);
extern uint64_t task_instance(const task*t);
extern uint64_t task_generation(const task*t);
/* Whether a caller uid matches this task's real, effective or saved uid. */
/* Replace a task's Linux comm name, truncating at TASK_COMM_LEN - 1. */
extern int task_set_comm(task*t,const char*name,size_t length);
/* Whether a caller uid may read this task's private state, as Linux ptrace. */
extern bool task_may_read(const task*t,uid_t uid);
/* Increment the task's state generation and tell the observers why. */
void task_note_change(task*t);
typedef enum task_event_kind{
	TASK_EVENT_CREATE,TASK_EVENT_EXEC,TASK_EVENT_EXIT,TASK_EVENT_CHANGE,
}task_event_kind;
typedef void(*task_event_fn)(task_event_kind kind,task*t);
#define REGISTER_TASK_OBSERVER(_func) \
	INITDATA(task_observer_##_func,INITDATA_TASK_OBSERVER,_func)
/* task/init.c: identity-only lifecycle notification to registered observers. */
extern void task_notify(task_event_kind kind,task*t);
/* task/sched/lifecycle.c: the referenced address space of a pinned task. */
extern struct mm_struct*task_mm_ref(task*t);
extern size_t task_thread_count(const task*t);
extern int task_user_frame_get(task*t,cpu_context*out);
/* One task's mappings, with file paths, copied for text and bus views. */
#define TASK_MAP_PATH_MAX 512
typedef struct task_map_record{
	uintn_t start,end;
	uint32_t prot,flags;
	off_t offset;
	dev_t dev;
	uint64_t ino;
	uintn_t brk_start,brk_end,start_stack;
	char path[TASK_MAP_PATH_MAX];
}task_map_record;
extern int task_maps_snapshot(
	task*t,task_map_record**out,size_t*count,uint64_t*generation
);
extern int task_maps_snapshot_mm(
	struct mm_struct*mm,task_map_record**out,size_t*count,
	uint64_t*generation
);
/* Free a rows array from task_maps_snapshot()/task_maps_snapshot_mm(). */
extern void task_maps_rows_free(task_map_record*rows);
extern unsigned task_maps_rows_outstanding(void);
extern size_t task_snapshot_get(task**out,size_t cap);
/* The tasks started after *last, 0 at first, in turn: none left once it returns 0. */
extern size_t task_snapshot_next(task**out,size_t cap,uint64_t*last);
extern int task_pid_snapshot(
	pid_t*out,size_t cap,size_t*written,size_t*total
);
#if defined(HAVE_task_info_snapshot)
extern int task_info_get(pid_t pid,task_info_snapshot*out);
extern int task_info_get_task(task*t,task_info_snapshot*out);
extern int task_cmdline_copy(pid_t pid,char*out,size_t cap,size_t*needed);
extern int task_environ_copy(task*t,struct mm_struct*mm,char*out,size_t cap,size_t*needed);
extern task_environment*task_environ_ref(task*t);
#endif
extern struct mm_struct*task_mm_reclaim_begin(task*t);
/*
 * The same, once whoever else reclaims it is done. Without one, *error is
 * EINTR when a signal ended that wait, EBUSY when only a CPU or an exit uses
 * it now, and anything else when there is nothing to reclaim from.
 */
extern struct mm_struct*task_mm_reclaim_begin_wait(task*t,int*error);
/* Debug access: a referenced address space and the last user-mode frame. */
extern struct mm_struct*task_mm_get(pid_t pid);
extern void task_mm_reclaim_end(struct mm_struct*mm);
extern int task_set_oom_score_adj(task*t,int value);
extern int task_get_oom_score_adj(task*t,int*out);
extern pid_t task_assign_pid(void);
#endif

extern int task_start(task*t);
// as task_start, for a child process parent began to fork with signal_fork_begin
extern int task_start_forked(task*t,task*parent);
extern int task_set_priority(task*t,int priority);
extern int task_set_nice(task*t,int nice_value);
extern int task_get_nice(task*t,int*out);
typedef enum task_ptrace_mode{
	TASK_PTRACE_REALCREDS,
	TASK_PTRACE_FSCREDS,
	TASK_PTRACE_ATTACH_REALCREDS,
	TASK_PTRACE_ATTACH_FSCREDS,
	TASK_PTRACE_NOAUDIT=0x100
}task_ptrace_mode;
#define TASK_PTRACE_MODE_MASK 0xff
extern int task_ptrace_snapshot(task*target,task_ptrace_mode mode,
	task_ptrace_snapshot_data*out);
extern bool task_ptrace_snapshot_mm_valid(
	const task*target,const task_ptrace_snapshot_data*snapshot
);
extern void task_ptrace_snapshot_release(task_ptrace_snapshot_data*snapshot);
extern bool task_ptrace_may_access(const task*target,task_ptrace_mode mode);
extern int task_ptrace_mm_get(task*target,task_ptrace_mode mode,struct mm_struct**out);
extern void task_ptrace_creds_current(task_ptrace_creds*out);
extern bool task_app_reaches(const task*target,uint64_t app,uint8_t role,const char*unit);
/* Whether the current task's user id may count towards target: not if another application has it too. */
extern bool task_app_reaches_current(const task*target);
/* The application that made an object which may outlive the task; app is 0 for none. */
typedef struct task_app_owner{
	uint64_t app;
	uint8_t role;
	char unit[64];
}task_app_owner;
extern void task_app_owner_current(task_app_owner*out);
/* The same rule for the current task and such an object. */
extern bool task_app_owner_admits(const task_app_owner*owner);
extern int task_ptrace_mm_get_as(task*target,task_ptrace_mode mode,
	const task_ptrace_creds*caller,struct mm_struct**out);
extern int task_ptrace_mm_environ_get(task*target,task_ptrace_mode mode,
	struct mm_struct**out,task_environment**environment);
extern uint64_t task_runtime_milliseconds(task*t);
extern uint64_t task_group_runtime_milliseconds(pid_t tgid);
extern void task_group_cputime_milliseconds(
	task*t,uint64_t*utime_ms,uint64_t*stime_ms
);
extern bool task_same_thread_group(const task*a,const task*b);
extern bool task_is_single_threaded(task*t);
extern int task_detach(task*t);
extern noreturn void task_exit(int code);
extern noreturn void task_exit_group(int code);
extern noreturn void task_exit_signal(int sig);
extern int task_join(task*t,int*code);
extern intn_t task_wait4(pid_t pid,int*status,int options);
/* Woken when any child changes state, for waitid and pidfd polling. */
extern wait_queue task_child_wait;
struct k_siginfo;
extern intn_t task_waitid(
	int which,pid_t id,struct k_siginfo*info,int options
);
// ns_pgid is what pgid is in the pid namespace of the caller
extern int task_set_pgid(task*t,pid_t pgid,uint32_t ns_pgid);
extern int task_set_sid(task*t);
// the process group and the session of the process of t
extern int task_job_ids(const task*t,pid_t*pgid,pid_t*sid);
// no process of the group has a parent outside of it, in the same session, to continue it once stopped
extern bool task_pgrp_orphaned(pid_t pgid);
extern int task_continue(task*t);
extern void task_cancel_continue(task*t);
extern void task_stop_current(int sig);
extern int task_wake(task*t);
extern void task_yield(void);
/* End every thread of t's process but t, as execve does; EAGAIN if the process itself ends. */
extern int task_exec_kill_threads(task*t);
/* A cooperative point outside IRQ, spinlock and kernel SIMD contexts. */
extern void task_yield_if_safe(void);
extern void task_block(task_state state);
extern void task_msleep(uint64_t ms);
extern int task_msleep_interruptible(uint64_t ms);
extern void task_sleep_interruptible(void);
extern void schedule(void);
extern void sched_tick(void);
extern int sched_init_cpu(void);
extern void sched_start(void);
extern void sched_kick_cpu(unsigned int index);
extern bool sched_is_enabled(void);
extern bool sched_can_block(void);
extern void sched_lock_acquire(void);
extern void sched_lock_release(void);
extern bool sched_lock_held(void);
/*
 * Anything that wakes a task takes sched_lock, so a section already holding
 * it leaves that work for sched_lock_release(), which does it on this CPU
 * right after letting the lock go.
 */
typedef enum sched_unlock_work{
	SCHED_UNLOCK_RCU,
	SCHED_UNLOCK_LMK,
	SCHED_UNLOCK_LOG,
	SCHED_UNLOCK_COUNT,
}sched_unlock_work;
// false when this CPU does not hold sched_lock: the caller does the work now
extern bool sched_unlock_defer(sched_unlock_work work);
extern size_t sched_runnable_count(void);
extern void sched_dump(void);
extern void sched_dump_waiters(void);
extern bool sched_cpu_ticks(size_t index, uint64_t *ticks);
extern bool sched_cpu_busy_time(size_t index,uint64_t*now,uint64_t*busy);
extern bool sched_cpu_is_busy(size_t index);
extern bool sched_cpu_task_name(size_t index,char*buffer,size_t length);
extern int sched_task_set_affinity(task*t,const cpumask_t*mask);
extern int sched_task_get_affinity(task*t,cpumask_t*mask);
extern void sched_numa_topology_update(void);
extern void sched_task_set_cpuset(task*t,const cpumask_t*mask);
extern noreturn void sched_idle_loop(void);

#if defined(HAVE_wait_queue)
extern int wait_queue_wait(wait_queue*wq);
extern int wait_queue_prepare_many(
	wait_queue_entry*entries,wait_queue*const*queues,size_t count,
	uint64_t timeout_ms,bool timed
);
extern int wait_queue_prepare_many_exclusive(
	wait_queue_entry*entries,wait_queue*const*queues,
	const bool*exclusive,size_t count,uint64_t timeout_ms,bool timed
);
extern int wait_queue_prepare_uninterruptible(
	wait_queue_entry*entry,wait_queue*wq,uint64_t timeout_ms,bool timed
);
extern void wait_queue_cancel_prepared(void);
extern int wait_queue_sleep_prepared(void);
#if defined(HAVE_spinlock)
extern int wait_queue_wait_guarded(wait_queue*wq,spinlock*guard);
extern int wait_queue_wait_guarded_uninterruptible(wait_queue*wq,spinlock*guard);
extern int wait_queue_wait_guarded_uninterruptible_timeout(
	wait_queue*wq,spinlock*guard,uint64_t ms
);
extern int wait_queue_wait_guarded_timeout(
	wait_queue*wq,spinlock*guard,uint64_t ms
);
extern int wait_queue_wait_guarded_irqsave(
	wait_queue*wq,spinlock*guard,uintn_t*flags
);
extern int wait_queue_wait_guarded_irqsave_killable(
	wait_queue*wq,spinlock*guard,uintn_t*flags
);
extern int wait_queue_wait_guarded_irqsave_uninterruptible(
	wait_queue*wq,spinlock*guard,uintn_t*flags
);
extern int wait_queue_wait_guarded_irqsave_timeout(
	wait_queue*wq,spinlock*guard,uintn_t*flags,uint64_t ms
);
#endif
extern int wait_queue_wait_timeout(wait_queue*wq,uint64_t ms);
extern int wait_queue_wake_one(wait_queue*wq);
extern int wait_queue_wake(wait_queue*wq);
extern int wait_queue_wake_all(wait_queue*wq);
/* Also usable by diagnostics emitted while this CPU owns sched_lock. */
extern int wait_queue_wake_all_context(wait_queue*wq);
#endif

#if defined(HAVE_cpu_context)
extern void arch_task_switch(
	cpu_context*from,cpu_context*to,uintn_t irq_flags,void*cookie
);
extern uintn_t arch_task_irq_flags(const cpu_context*ctx);
extern uintn_t arch_task_context_sp(const cpu_context*ctx);
extern void arch_task_init_context(cpu_context*ctx);
extern void arch_task_switch_user_tls(const task*t);
#if defined(__x86_64__)
extern bool arch_task_user_tls_valid(uintn_t address);
#endif
extern void arch_task_user_vector_enter(const task*t);
extern void arch_task_user_vector_return(void);
extern void arch_task_user_vector_exit(task*t);
extern bool arch_task_sve_trap(task*t,cpu_context*ctx);
extern void arch_task_sve_disable(task*t);
extern bool arch_task_sve_active(const task*t);
extern void arch_task_sve_copy_out(const task*t,void*predicates,void*ffr);
extern void arch_task_sve_copy_in(task*t,const void*predicates,const void*ffr);
#endif

extern noreturn void task_entry_trampoline(void);
extern task*user_task_create(const char*name,const char*path);
extern task*user_task_create_args(
	const char*name,const char*path,char*const argv[],char*const envp[]
);
extern task*user_task_create_init_args(
	const char*name,const char*path,char*const argv[],char*const envp[]
);
extern int user_task_run(const char*name,const char*path);
extern intn_t task_fork(void);
extern intn_t task_clone(
	uintn_t flags,uintn_t stack,uintn_t parent_tid,
	uintn_t tls,uintn_t child_tid,uintn_t exit_signal,uintn_t pidfd_at
);
extern void futex_task_exit(task*t);
extern intn_t task_execve(
	const char*path,char*const argv[],char*const envp[],uint32_t file_flags
);
/* Consumes the file reference on both success and failure. */
extern intn_t task_execve_file(
	struct file*file,const char*path,
	char*const argv[],char*const envp[],uint32_t file_flags
);
extern noreturn void arch_enter_user(uintn_t entry,uintn_t stack);
#endif

#if defined(HAVE_cpu_context)
extern noreturn void arch_user_return(cpu_context*ctx);
#endif

#ifdef __cplusplus
}
#endif
#endif
