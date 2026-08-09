/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Task (thread) description and scheduler interface
 *
 */

#ifndef _KERNEL_TASK_H
#define _KERNEL_TASK_H
#include<kernel/spinlock.h>
#ifdef __cplusplus
extern "C"{
#endif
typedef enum task_scope task_scope;
typedef enum task_state task_state;
typedef struct task task;
typedef struct wait_queue wait_queue;
typedef struct wait_queue_entry wait_queue_entry;
typedef struct task_info_snapshot task_info_snapshot;
struct file;

enum task_scope{
	TASK_KERN,
	TASK_USER,
};

/*
 * Task life cycle:
 *
 *   task_new / task_init_kernel      -> TASK_NEW
 *   task_start                       -> TASK_READY   (on the run queue)
 *   schedule picks it                -> TASK_RUNNING (owns a cpu)
 *   task_block / task_msleep         -> TASK_SLEEP / TASK_UNINTERRUPT
 *   task_wake                        -> TASK_READY
 *   task_exit                        -> TASK_ZOMBIE  (exit code readable)
 *   reaped by task_join / the reaper -> TASK_DEAD    (memory released)
 *
 * TASK_RUNNING is kept as value 0 so that a zeroed task looks running
 * instead of accidentally looking runnable.
 */
enum task_state{
	TASK_RUNNING,      // currently executing on a cpu
	TASK_UNINTERRUPT,  // blocked, will not be woken by signals
	TASK_SLEEP,        // blocked, interruptible
	TASK_NEW,          // initialized, never scheduled yet
	TASK_READY,        // runnable, waiting on the run queue
	TASK_STOPPED,      // stopped by a job-control signal
	TASK_ZOMBIE,       // finished, waiting to be reaped
	TASK_DEAD,         // reaped, about to be released
};

/* task.node belongs only to the scheduler; waits use wait_queue_entry. */
enum task_queue_kind{
	TASK_QUEUE_NONE,
	TASK_QUEUE_READY,
	TASK_QUEUE_WAIT,
};

#if defined(HAVE_pid_t)
struct task_info_snapshot{
	pid_t pid,ppid,pgid,sid;
	task_state state;
	int priority;
	char name[64];
};
#define HAVE_task_info_snapshot
#endif

// smaller value means higher priority
#define TASK_PRIORITY_HIGHEST 0
#define TASK_PRIORITY_DEFAULT 16
#define TASK_PRIORITY_LOWEST  31
#define TASK_PRIORITY_IDLE    32

// how many scheduler ticks a task may run before being preempted
#define TASK_SLICE_DEFAULT 10

// Linux-compatible OOM adjustment range; the minimum disables selection
#define OOM_SCORE_ADJ_MIN (-1000)
#define OOM_SCORE_ADJ_MAX 1000

// written at the lowest address of a kernel stack to detect overflow
#define TASK_STACK_MAGIC ULL(0x5453544B4E52454B)

#if defined(HAVE_list)
struct wait_queue{
	list_queue waiters;
	const char*name;
	uint64_t generation;
};
#define HAVE_wait_queue
#define wait_queue_initiator(_name) \
	(wait_queue){.waiters=list_queue_initiator,.name=(_name),.generation=0}

/*
 * A waiter is separate from task.node because one sleeping task may need to
 * subscribe to several independent event sources. sched_lock protects both
 * links and guarantees that waking one entry detaches all of the task's
 * other entries before the task becomes runnable.
 */
struct wait_queue_entry{
	list queue_node;
	list task_node;
	wait_queue*queue;
	task*owner;
	bool exclusive;
};
#define HAVE_wait_queue_entry
#define wait_queue_entry_initiator \
	(wait_queue_entry){{NULL,NULL},{NULL,NULL},NULL,NULL,false}
#endif

#if \
	defined(HAVE_pid_t)&&\
	defined(HAVE_size_t)&&\
	defined(HAVE_bool)&&\
	defined(HAVE_uint64_t)&&\
	defined(HAVE_list)&&\
	defined(HAVE_wait_queue)&&\
	defined(HAVE_cpu_context)
struct task{
	// linkage into the run queue or into a wait queue
	list node;
	enum task_queue_kind queue_kind;
	// independent linkage for deadline ordered sleeps
	list timer_node;
	bool timed_queued;
	// linkage into the global task list
	list all;
	pid_t pid;
	// scheduler ownership plus short-lived lookup/snapshot references
	int refs;
	// process relationship and job-control identity
	pid_t ppid;
	pid_t pgid;
	pid_t sid;
	list_ext*mem;
	char*name;
	/* NUL-separated argv as exported through /proc/<pid>/cmdline. */
	char*cmdline;
	size_t cmdline_len;
	void*stack;
	size_t stack_len;
	task_scope scope;
	task_state state;
	void*entrypoint;
	void*arg;
	// scheduling parameters
	int priority;
	/*
	 * Which run queue this task was put in. Priority can change while a
	 * task is queued, so the queue it is actually in has to be recorded
	 * rather than recomputed, or it would be taken out of the wrong one.
	 */
	unsigned queued_priority;
	int slice;
	// exit status, valid once the state is TASK_ZOMBIE
	int exit_code;
	int exit_signal;
	int oom_score_adj;
	int stop_signal;
	bool stop_reported;
	// wake up deadline in milliseconds, 0 when not sleeping on time
	uint64_t wake_at;
	// number of times this task was switched in
	uint64_t switches;
	// cpu currently running this task, NULL when not running
	struct cpu*oncpu;
	// first wait queue this task is blocked on, retained for diagnostics
	wait_queue*waiting;
	// all active wait subscriptions, including the embedded legacy entry
	list_queue wait_entries;
	wait_queue_entry wait_entry;
	// user address space, NULL for a kernel only task
	struct mm_struct*mm;
	/*
	 * Open file descriptors, NULL for a kernel only task. Declared through
	 * an incomplete struct so that holding a task does not require the
	 * descriptor header, the same way mm_struct is handled.
	 */
	struct fd_table*files;
	// current working directory, held by reference
	struct file*cwd;
	// pending and blocked signals, and what to do with them
	struct signal_state*signals;
	// entry point and stack of the user image, once one has been loaded
	uintn_t user_entry;
	uintn_t user_stack;
	/*
	 * The trap frame of the syscall currently being serviced, or NULL.
	 * fork needs it: the child has to resume from exactly where its parent
	 * trapped, with a different value in x0.
	 */
	cpu_context*trap_ctx;
	// tasks blocked in task_join waiting for this one to exit
	wait_queue exited;
	// set by the scheduler tick to ask for a reschedule
	bool need_resched;
	// idle tasks never enter the run queue
	bool is_idle;
	// selected by an OOM event; prevents duplicate concurrent selection
	bool oom_victim;
	// exit detached mm but has not finished returning its pages yet
	bool mm_releasing;
	// direct reclaim temporarily keeps this task off every cpu
	bool mm_reclaiming;
	bool reclaim_wake_pending;
	bool reclaim_was_ready;
	// detached tasks are released by the reaper instead of task_join
	bool detached;
	/* Task-scoped performance events are serialized independently of sched_lock. */
	spinlock perf_lock;
	struct perf_task_event*perf_events;
	bool perf_exited;
	// keep the (large) cpu context last
	cpu_context ctx;
};
#define HAVE_task
#endif

/*
 * The prototypes only need the task typedef, so they are gated on the basic
 * integer types rather than on HAVE_task. That way a caller does not have to
 * pull the arch cpu_context header in just to start a task.
 */
#if defined(HAVE_bool)&&defined(HAVE_size_t)&&defined(HAVE_uint64_t)&&defined(HAVE_pid_t)

// kernel/task/task.c: allocate a zeroed task and assign a pid
extern task*task_new(void);

// kernel/task/task.c: release a task, its stack and its name
extern void task_free(task*t);

// hold/release a task object across a lookup or scheduler-list snapshot
extern task*task_get(task*t);
extern void task_put(task*t);

// kernel/task/task.c: task running on the current cpu, NULL before sched_init_cpu
extern task*task_current(void);

// kernel/task/task.c: pid of a task, or a negative errno
extern pid_t task_get_pid(task*t);

/* Return a referenced current-working-directory handle, or NULL. */
extern struct file*task_get_cwd(task*t);

// kernel/task/task.c: human readable name of a task state
extern const char*task_state_to_str(task_state st,const char*def);

#if defined(HAVE_runnable_t)
// kernel/task/task.c: prepare a kernel task, allocating its stack
extern int task_init_kernel(task*task,char*name,runnable_t*entry,void*arg);

// kernel/task/task.c: allocate and prepare a detached kernel task
extern task*task_create_kernel(const char*name,runnable_t*entry,void*arg);

// kernel/task/task.c: allocate and prepare a kernel task with all knobs
extern task*task_create_kernel_ex(
	const char*name,
	runnable_t*entry,
	void*arg,
	int priority,
	bool detached
);

// kernel/arch/<arch>/kernel/task.c: fill the initial cpu context of a kernel task
extern int arch_task_init_kernel(task*task,char*name,runnable_t*entry,void*arg);
#endif

#if defined(HAVE_pid_t)
// kernel/task/task.c: look up a task by pid
extern task*task_find(pid_t pid);

// the same lookup with a reference held for the caller
extern task*task_find_get(pid_t pid);

// take references to up to cap tasks from the global scheduler list
extern size_t task_snapshot_get(task**out,size_t cap);

// coherently copy the current non-idle PID list
extern int task_pid_snapshot(
	pid_t*out,size_t cap,size_t*written,size_t*total
);

#if defined(HAVE_task_info_snapshot)
// coherently copy the proc-visible identity and scheduler state of one task
extern int task_info_get(pid_t pid,task_info_snapshot*out);

/* Query or copy the current NUL-separated argv without exposing its pointer. */
extern int task_cmdline_copy(pid_t pid,char*out,size_t cap,size_t*needed);
#endif

/*
 * Keep a task's mm stable and prevent every task sharing it from entering
 * userspace while pages are reclaimed or migrated. Returns one mm reference,
 * released by end.
 */
extern struct mm_struct*task_mm_reclaim_begin(task*t);
extern void task_mm_reclaim_end(struct mm_struct*mm);

// validated Linux-range OOM adjustment accessors
extern int task_set_oom_score_adj(task*t,int value);
extern int task_get_oom_score_adj(task*t,int*out);

// kernel/task/task.c: allocate a unique pid
extern pid_t task_assign_pid(void);
#endif

// kernel/task/sched.c: make a prepared task runnable
extern int task_start(task*t);

// kernel/task/sched.c: change the priority of a task
extern int task_set_priority(task*t,int priority);

// kernel/task/sched.c: mark the current task detached
extern int task_detach(task*t);

// kernel/task/sched.c: terminate the current task, never returns
extern noreturn void task_exit(int code);

// terminate the current task because of a signal, never returns
extern noreturn void task_exit_signal(int sig);

// kernel/task/sched.c: block until t exits, then reap it
extern int task_join(task*t,int*code);

// wait4 process-child semantics, returning a pid or a negative errno
extern intn_t task_wait4(pid_t pid,int*status,int options);

// process group, session and stop/continue support
extern int task_set_pgid(task*t,pid_t pgid);
extern int task_set_sid(task*t);
extern int task_continue(task*t);
extern void task_stop_current(int sig);

// kernel/task/sched.c: move a blocked task back to the run queue
extern int task_wake(task*t);

// kernel/task/sched.c: give up the cpu but stay runnable
extern void task_yield(void);

// kernel/task/sched.c: block the current task in the given state
extern void task_block(task_state state);

// kernel/task/sched.c: block the current task for at least ms milliseconds
extern void task_msleep(uint64_t ms);
/*
 * The same, but a signal cuts the sleep short and the call reports EINTR.
 * task_sleep_interruptible() has no deadline at all and is what a wait for
 * a signal is built on.
 */
extern int task_msleep_interruptible(uint64_t ms);
extern void task_sleep_interruptible(void);

// kernel/task/sched.c: pick another task and switch to it
extern void schedule(void);

// kernel/task/sched.c: account one tick against the running task
extern void sched_tick(void);

// kernel/task/sched.c: create the idle task of the calling cpu
extern int sched_init_cpu(void);

// kernel/task/sched.c: allow schedule() to actually switch tasks
extern void sched_start(void);

// kernel/task/sched.c: true once sched_start has been called
extern bool sched_is_enabled(void);

/*
 * sched_lock is also taken by wait-queue wakeups from interrupt handlers.
 * These wrappers mask local interrupts before taking it and restore the
 * previous state after release, so an IRQ cannot deadlock against the task it
 * interrupted while preserving an already-masked caller's state.
 */
extern void sched_lock_acquire(void);
extern void sched_lock_release(void);

// kernel/task/sched.c: number of tasks currently runnable
extern size_t sched_runnable_count(void);

// kernel/task/sched.c: log the state of every known task
extern void sched_dump(void);

// kernel/task/selftest.c: exercise the scheduler, needs a task context
extern void sched_self_test(void);

// kernel/task/sched.c: idle loop of a cpu, runs the scheduler, never returns
extern noreturn void sched_idle_loop(void);

#if defined(HAVE_wait_queue)
// kernel/task/wait.c: block the current task on a wait queue
extern int wait_queue_wait(wait_queue*wq);
/*
 * Register the current task on several queues without sleeping yet. This
 * lets a caller register, re-check all readiness conditions, then either
 * cancel or sleep without a lost-wakeup window. Entries must remain alive
 * until wait_queue_cancel_prepared() or wait_queue_sleep_prepared() returns.
 */
extern int wait_queue_prepare_many(
	wait_queue_entry*entries,wait_queue*const*queues,size_t count,
	uint64_t timeout_ms,bool timed
);
extern int wait_queue_prepare_many_exclusive(
	wait_queue_entry*entries,wait_queue*const*queues,
	const bool*exclusive,size_t count,uint64_t timeout_ms,bool timed
);
extern void wait_queue_cancel_prepared(void);
extern int wait_queue_sleep_prepared(void);
#if defined(HAVE_spinlock)
/*
 * Sleep on wq while holding a lock of the caller's own, releasing it for the
 * duration and taking it again on the way back. Registering on the queue
 * happens while that lock is still held, so a wake up cannot slip between
 * the caller observing its condition and this task going to sleep. Returns
 * EINTR when a signal is pending.
 */
extern int wait_queue_wait_guarded(wait_queue*wq,spinlock*guard);
/* The same contract for a guard held with spinlock_lock_irqsave(). */
extern int wait_queue_wait_guarded_irqsave(
	wait_queue*wq,spinlock*guard,uintn_t*flags
);
/* Guarded IRQ-safe wait with a relative millisecond deadline. */
extern int wait_queue_wait_guarded_irqsave_timeout(
	wait_queue*wq,spinlock*guard,uintn_t*flags,uint64_t ms
);
#endif
// kernel/task/wait.c: block on a wait queue with a millisecond timeout
extern int wait_queue_wait_timeout(wait_queue*wq,uint64_t ms);

// kernel/task/wait.c: wake the first task blocked on a wait queue
extern int wait_queue_wake_one(wait_queue*wq);

/*
 * Wake every non-exclusive waiter and one exclusive waiter. Device event
 * sources use this operation so EPOLLEXCLUSIVE avoids a thundering herd
 * without changing the behavior of ordinary poll waiters.
 */
extern int wait_queue_wake(wait_queue*wq);

// kernel/task/wait.c: wake every task blocked on a wait queue
extern int wait_queue_wake_all(wait_queue*wq);
#endif

#if defined(HAVE_cpu_context)
// kernel/arch/<arch>/kernel/switch.S: save into from, restore to
/* Save the supplied interrupt state before restoring the incoming context. */
extern void arch_task_switch(
	cpu_context*from,cpu_context*to,uintn_t irq_flags,void*cookie
);

// Return the interrupt state carried by an architecture context.
extern uintn_t arch_task_irq_flags(const cpu_context*ctx);

// Return the kernel stack pointer carried by an architecture context.
extern uintn_t arch_task_context_sp(const cpu_context*ctx);

// kernel/arch/<arch>/kernel/task.c: zero a context and tag it with the arch
extern void arch_task_init_context(cpu_context*ctx);
#endif

// kernel/task/task.c: first instruction of every new kernel task
extern noreturn void task_entry_trampoline(void);

// kernel/task/user.c: create a task that loads path and runs it at EL0
extern task*user_task_create(const char*name,const char*path);
extern task*user_task_create_args(
	const char*name,const char*path,char*const argv[],char*const envp[]
);

// kernel/task/user.c: create the unique userspace init task with PID 1
extern task*user_task_create_init_args(
	const char*name,const char*path,char*const argv[],char*const envp[]
);

// kernel/task/user.c: the same, started immediately
extern int user_task_run(const char*name,const char*path);

/*
 * kernel/task/user.c: duplicate the calling user task.
 *
 * Returns the child's pid in the parent and 0 in the child, which resumes
 * from the same trap frame. The address space is shared copy-on-write.
 */
extern intn_t task_fork(void);

// replace the calling user image; success returns its initial stack pointer
extern intn_t task_execve(const char*path,char*const argv[],char*const envp[]);

/*
 * kernel/arch/<arch>/kernel/user.S: drop to EL0.
 *
 * Never returns: the task leaves through a syscall or a fatal fault. The
 * kernel stack pointer stays where it is, so the exception taken on the next
 * syscall builds its context on this task's own kernel stack.
 */
extern noreturn void arch_enter_user(uintn_t entry,uintn_t stack);
#endif

#if defined(HAVE_cpu_context)
// kernel/arch/<arch>/kernel/user.S: return to EL0 with an exact register state
extern noreturn void arch_user_return(cpu_context*ctx);
#endif
#ifdef __cplusplus
}
#endif
#endif
