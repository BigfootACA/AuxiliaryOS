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
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<sys/types.h>
#include<context.h>
#include<kernel/task/context.h>
#include<kernel/task/ktimer.h>
#include<kernel/task/environment.h>
#include<kernel/task/restart.h>
#include<kernel/task/cpumask.h>
#include<kernel/mm/nodemask.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/ns/pid-number.h>
#ifdef __cplusplus
extern "C"{
#endif
typedef enum task_scope task_scope;
typedef enum task_state task_state;
typedef struct task task;
typedef struct mempolicy mempolicy_t;
typedef struct wait_queue wait_queue;
typedef struct wait_queue_entry wait_queue_entry;
typedef struct task_info_snapshot task_info_snapshot;
struct sched_cpu;
struct blk_plug;
struct file;
struct exec_binding;
struct nsproxy;
struct fs_context;
struct perm_cred;

enum aux_role {
	AUX_ROLE_NONE,
	AUX_ROLE_SERVICE,
	AUX_ROLE_ADMIN,
	AUX_ROLE_MANAGER,
	AUX_ROLE_ACCESSIBILITY,
};

#define AUX_SERVICE_GRANT_APP_EVENTS (UINT64_C(1) << 0)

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

#define TASK_NGROUPS 32
#define TASK_COMM_LEN 16

#if defined(HAVE_pid_t)
struct task_info_snapshot{
	pid_t pid;
	pid_t tgid;
	pid_t ppid;
	pid_t pgid;
	pid_t sid;
	task_state state;
	task_scope scope;
	bool has_mm;
	size_t thread_count;
	int priority;
	int nice_value;
	/* Accumulated cpu time, including the slice currently being run. */
	uint64_t runtime_ms;
	/* Number of times the scheduler selected this task. */
	uint64_t switches;
	/* Resident pages of the user address space, zero for kernel tasks. */
	uint64_t rss_pages;
	uint64_t rss_limit;
	uint64_t start_ns;
	int exit_code;
	int exit_signal;
	int parent_exit_signal;
	int group_exit_code;
	int group_exit_signal;
	bool group_exited;
	uint64_t utime_ms,stime_ms;
	uint64_t signal_pending;
	uint64_t signal_blocked;
	uint64_t signal_shared_pending;
	uint64_t signal_ignored;
	uint64_t signal_caught;
	uint64_t voluntary_switches,involuntary_switches;
	uint64_t fd_limit;
	uint64_t sigpending_limit;
	mode_t umask;
	uint64_t flags;
	int cpu;
	uint32_t sched_policy;
	uid_t uid,euid,suid,fsuid;
	gid_t gid,egid,sgid,fsgid;
	uint64_t cap_inheritable;
	uint64_t cap_permitted;
	uint64_t cap_effective;
	uint64_t cap_bounding;
	uint64_t cap_ambient;
	uint32_t securebits;
	bool no_new_privs;
	uint32_t ngroups;
	unsigned seccomp_filters;
	gid_t groups[TASK_NGROUPS];
	char name[64];
	uint8_t aux_role;
	char aux_role_unit[64];
	bool aux_role_grant_admin;
};
#define HAVE_task_info_snapshot
#endif

/* Linux PF_KTHREAD, exposed through /proc/<pid>/stat and status. */
#define TASK_FLAG_IDLE      UINT64_C(0x00000002)
#define TASK_FLAG_EXITING   UINT64_C(0x00000004)
#define TASK_FLAG_SIGNALED  UINT64_C(0x00000400)
#define TASK_FLAG_KTHREAD   UINT64_C(0x00200000)

// smaller value means higher priority
#define TASK_PRIORITY_HIGHEST 0
#define TASK_PRIORITY_DEFAULT 16
#define TASK_PRIORITY_LOWEST  31
#define TASK_PRIORITY_IDLE    32

// how many scheduler ticks a task may run before being preempted
#define TASK_SLICE_DEFAULT 10
// clockevent_tick() calls sched_tick() at this rate
#define SCHED_TICK_HZ 100U
// the timeout used to keep one CPU from preempting on every wake
#define TASK_SLICE_MS (TASK_SLICE_DEFAULT * (1000U / SCHED_TICK_HZ))
// supplementary groups a task can be in, as setgroups takes them
// the umask every task starts with, as Linux's first process has
#define TASK_UMASK_DEFAULT 0022
// resource limits, numbered as Linux's RLIMIT_*
#define TASK_RLIMITS 16
#define TASK_RLIMIT_NOFILE 7
#define TASK_RLIMIT_MEMLOCK 8
#define TASK_RLIMIT_LOCKS 10
#define TASK_RLIMIT_SIGPENDING 11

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
	/* Hash linkage for scheduler-protected PID lookup. */
	list pid_hash;
	pid_t pid;
	/* Per-thread errno, kept out of CPU storage used by interrupt handlers. */
	int errno_value;
	/* Linux thread-group id. Process leaders have tgid == pid. */
	pid_t tgid;
	/* Live leader that took this task's PID during a non-leader exec. */
	struct task*exec_successor;
	/*
	 * Mount namespace path lookup asked the syscall dispatcher to restart
	 * this call after an active mount move cleared. The dispatcher owns
	 * active/pending; filesystem code only raises the pending bit while a
	 * syscall is being executed and restarting is safe.
	 */
	bool mount_restart_active;
	bool mount_restart_pending;
	unsigned mount_restart_block;
	/* Boot-relative start time, unique among tasks and never reused. */
	uint64_t start_ns;
	/* Object identity and state generation, neither reused within a boot. */
	uint64_t instance,generation;
	// scheduler ownership plus short-lived lookup/snapshot references
	int refs;
	// CLONE_THREAD group membership and process-shared signal state
	list group_node;
	struct task_group*group;
	/* Removed from group members at reap; group ref drops at task_destroy. */
	bool group_member_reaped;
	// process relationship and job-control identity
	pid_t ppid;
	// the thread of that process it is the child of, which __WNOTHREAD waits by
	pid_t parent_thread;
	pid_t pgid;
	pid_t sid;
	list_ext*mem;
	char*name;
	/* NUL-separated argv as exported through /proc/<pid>/cmdline. */
	char*cmdline;
	task_environment*environ;
	size_t cmdline_len;
	void*stack;
	size_t stack_len;
	struct blk_plug*blk_plug;
	unsigned blk_dispatch_depth;
	task_scope scope;
	task_state state;
	void*entrypoint;
	void*arg;
	// scheduling parameters
	int priority;
	/* POSIX nice value retained exactly; priority is the scheduler mapping. */
	int nice_value;
	/*
	 * Which run queue this task was put in. Priority can change while a
	 * task is queued, so the queue it is actually in has to be recorded
	 * rather than recomputed, or it would be taken out of the wrong one.
	 */
	unsigned queued_priority;
	int slice;
	/* CPU that selected this task for its next switch, under sched_lock. */
	struct sched_cpu*wake_target_cpu;
	// exit status, valid once the state is TASK_ZOMBIE
	int exit_code;
	int exit_signal;
	/* Signal delivered to the parent when this task exits. */
	int parent_exit_signal;
	/*
	 * The programs run so far, and what that was of the parent as it made
	 * this one: only the program that asked for another exit signal gets it,
	 * and one run since is sent SIGCHLD.
	 */
	uint64_t exec_id;
	uint64_t parent_exec_id;
	/*
	 * On a process's leader: the process ended as a whole, by exit_group or
	 * a fatal signal, which is its status whichever thread went last, as
	 * Linux's group_exit_code; the first one to end it decides.
	 */
	bool group_exited;
	int group_exit_code;
	int group_exit_signal;
	/*
	 * Killed as a thread by execve, which replaces the process it belonged
	 * to: ending this one must not end that process and must not set its
	 * group status.
	 */
	bool exit_thread_only;
	int oom_score_adj;
	/* Current task is reclaiming; allocations must not recurse or invoke OOM. */
	bool memalloc;
	int stop_signal;
	/* SIGCONT arrived before this stop was delivered, under sched_lock. */
	bool stop_cancel;
	/*
	 * Of the process, kept in its first thread even once that ended, under
	 * sched_lock: a stop and a continue no wait has reported yet, whichever
	 * thread it was, and a count of these and its end, as SIGCHLD tells only
	 * the last.
	 */
	bool stop_unreported;
	bool continued_unreported;
	uint32_t change_seq;
	// wake up deadline in milliseconds, 0 when not sleeping on time
	uint64_t wake_at;
	// number of times this task was switched in
	uint64_t switches;
	uint64_t voluntary_switches,involuntary_switches;
	/* Linux PF_* flags exported by /proc/<pid>/stat field 9. */
	uint64_t flags;
	uint64_t runtime_ms;
	uint64_t run_started_ms;
	bool group_runtime_accounted;
	// cpu currently running this task, NULL when not running
	struct cpu*oncpu;
	/* Last CPU on which the scheduler dispatched this task; -1 before that. */
	int last_cpu;
	/* Protected by sched_lock; the fast scheduler path reads this atomically. */
	struct cpu*bound_cpu;
	/* CPUs this task may run on, protected by sched_lock. */
	cpumask_t affinity;
	/* Effective cgroup CPU set, updated with the task's cgroup. */
	cpumask_t cpuset_cpus;
	/* Effective cgroup memory-node set used by every allocation. */
	nodemask_t mems_allowed;
	spinlock mems_lock;
	/* Node selected for the next wake, protected by sched_lock. */
	int node_nid;
	/* A safe checkpoint acknowledged an active machine handoff. */
	bool handoff_frozen;
	/* An explicitly freezable wait can be woken to reach its safe checkpoint. */
	bool handoff_waitable;
	/* A WQ_FREEZE_LATE worker, and whether it is running an item. */
	bool handoff_late;
	bool handoff_busy;
	// first wait queue this task is blocked on, retained for diagnostics
	wait_queue*waiting;
	// all active wait subscriptions, including the embedded legacy entry
	list_queue wait_entries;
	wait_queue_entry wait_entry;
	// user address space, NULL for a kernel only task
	struct mm_struct*mm;
	// its last fault was one the protection of the memory did not allow
	bool fault_refused;
	/* Default NUMA memory policy for allocations made by this thread. */
	mempolicy_t*mempolicy;
	spinlock mempolicy_lock;
	uint64_t mempolicy_cursor;
	struct exec_binding*exec_binding;
	uint64_t image_status;
	bool image_status_valid;
	uint8_t image_exit_data[256];
	uint16_t image_exit_data_size;
	int exec_error;
	/*
	 * Open file descriptors, NULL for a kernel only task. Declared through
	 * an incomplete struct so that holding a task does not require the
	 * descriptor header, the same way mm_struct is handled.
	 */
	struct fd_table*files;
	/* Root, working directory and umask, shared by CLONE_FS. */
	struct fs_context*fs;
	// pending and blocked signals, and what to do with them
	struct signal_state*signals;
	// entry point and stack of the user image, once one has been loaded
	uintn_t user_entry;
	uintn_t user_stack;
	/* User thread pointer restored into TPIDR_EL0/TPIDRURW on each switch. */
	uintn_t user_tls;
	/* Fixed 128-bit SVE predicates and FFR; Z low halves live in cpu_context. */
	uint8_t sve_p[16][2];
	uint8_t sve_ffr[2];
	bool sve_active;
	/* CLONE_CHILD_CLEARTID address, cleared and futex-woken at thread exit. */
	uintn_t clear_child_tid;
	/*
	 * The trap frame of the syscall currently being serviced, or NULL.
	 * fork needs it: the child has to resume from exactly where its parent
	 * trapped, with a different value in x0.
	 */
	cpu_context*trap_ctx;
	// whether that syscall, or the last one, is to be made again; its own
	task_restart restart;
	/* The frame of the last entry from user mode, on this task's kernel
	 * stack. Debug readers copy it; it is stale while user code runs. */
	cpu_context*user_frame;
	// tasks blocked in task_join waiting for this one to exit
	wait_queue exited;
	// CLONE_VFORK parent waiting for this child to exec or exit
	wait_queue vfork;
	bool vfork_exec_done;
	// set by the scheduler tick to ask for a reschedule
	bool need_resched;
	// idle tasks never enter the run queue
	bool is_idle;
	// the CPU's lock/irq_save depth while this task is switched out, its switch included
	unsigned atomic_depth;
	// the CPU's held spinlock depth while this task is switched out
	unsigned spinlock_depth;
	// explicit irq_save() sections owned by this task while it is switched out
	unsigned irq_save_depth;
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
	/* In its exit path: its published names end there, before it is a zombie. */
	bool exiting;
	/* A fatal fault is already being captured for this task. */
	bool tombstone_capturing;
	// told to die because another thread of its process ended it
	bool group_killed;
	/*
	 * PR_SET_CHILD_SUBREAPER: orphans below this process are handed to it
	 * rather than to init. Kept by fork's child as Linux does not, cleared.
	 */
	bool child_subreaper;
	// PR_SET_PDEATHSIG: the signal sent when the parent process ends, 0 for none
	int pdeath_signal;
	// its parent ended and pdeath_signal is yet to be sent, under sched_lock
	bool pdeath_due;
	// a zombie its new parent is yet to be told of, under sched_lock
	bool handed_over;
	// its place in sched_tasks, which grows from one started task to the next
	uint64_t start_seq;
	// the last walk of a signal to many there was as its making began, 0 until known
	uint64_t made_walk;
	// PR_SET_NO_NEW_PRIVS: exec never grants ids, kept across fork and exec
	bool no_new_privs;
#ifdef CONFIG_MM_SELFTEST
	size_t vmalloc_test_populated,vmalloc_test_released;
#endif
	struct seccomp_filter*seccomp;
	// frames network links made in software are handing on, one within another
	uint8_t net_nesting;
	// kthread_stop() asked it to end, which kthread_should_stop() tells it
	bool kthread_stopping;
	// its control group, referenced, NULL for the root; still counted in it until it ends
	struct cgroup*cgroup;
	/* Namespaces this task lives in; replaced as one immutable bundle. */
	struct nsproxy*nsproxy;
	/* Numbers in every PID namespace from the initial one to the active. */
	struct task_pid_number pid_numbers[32];
	struct task_pid_number tgid_numbers[32];
	/* Relationship numbers in the active PID namespace. */
	uint32_t ns_ppid,ns_pgid,ns_sid;
	/* Serializes replacing the task's execution context. */
	spinlock context_lock;
	uint64_t context_generation;
	bool cgroup_live;
	// ended: never counted in a group again
	bool cgroup_exited;
	/* Removed from the task list by wait, join or the detached reaper. */
	bool reaped;
	// getrlimit and setrlimit, kept across fork and exec, RLIM_INFINITY unlimited
	struct task_rlimit{
		uint64_t cur;
		uint64_t max;
	}rlimits[TASK_RLIMITS];
	/*
	 * Credentials as Linux has them, each thread its own: real, effective
	 * and saved user and group ids, and supplementary groups. fork and
	 * clone copy them; 0 is root, which every task starts as.
	 */
	uid_t uid,euid,suid,fsuid;
	gid_t gid,egid,sgid,fsgid;
	void *security;
	void *cred_security;
	/*
	 * Phase 1 system-role credential.  The pending role is inherited by
	 * fork and becomes active only for a trusted kifs image.
	 */
	uint8_t aux_role;
	uint8_t aux_role_pending;
	/* Kernel-stamped service instance carried across fork, never user supplied. */
	uint64_t aux_role_instance;
	uid_t aux_role_service_uid;
	gid_t aux_role_service_gid;
	uint64_t aux_role_image;
	char aux_role_unit[64];
	bool aux_role_grant_admin;
	bool aux_role_grant_accessibility;
	uint64_t aux_service_grants;
	uint64_t aux_role_pending_grants;
	uint64_t aux_app;
	uint8_t aux_app_role;
	char aux_app_unit[64];
	uint32_t ngroups;
	gid_t groups[TASK_NGROUPS];
	/*
	 * Linux capability sets as far as this kernel implements them: the
	 * effective, permitted and inheritable masks of capabilities below 64,
	 * and the keep-caps flag that lets a root program retain permitted ones
	 * while it gives up its user id.
	 */
	uint64_t cap_permitted;
	uint64_t cap_effective;
	const struct perm_cred *perm_override;
	uint64_t cap_inheritable;
	/* Capabilities an exec may give the task; only lowered, never raised.
	 */
	uint64_t cap_bounding;
	/* Capabilities raised into every program this task execs. */
	uint64_t cap_ambient;
	bool keep_caps;
	/* Linux securebits: root and set-id fixups, and their locks. */
	uint32_t securebits;
	/* Linux scheduler policy and personality, inherited across fork. */
	uint32_t sched_policy;
	uint32_t personality;
	/* ITIMER_REAL, kept per task and armed on the kernel timer queue. */
	ktimer itimer;
	spinlock itimer_lock;
	bool itimer_armed;
	uint64_t itimer_interval;
	/* Task-scoped performance events are serialized independently of sched_lock. */
	spinlock perf_lock;
	struct perf_task_event*perf_events;
	bool perf_exited;
	// keep the (large) cpu context last
	cpu_context ctx;
};
#define HAVE_task
#endif

#include<kernel/task/task-api.h>
#ifdef __cplusplus
}
#endif
#endif
