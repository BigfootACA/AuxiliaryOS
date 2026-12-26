/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Signals
 *
 * Signal numbers and masks follow Linux. Signal frames and the user-facing
 * sigaction structure use the native AArch64 or ARM ABI.
 *
 * Signal dispositions are shared by CLONE_SIGHAND threads. Pending signals
 * and blocked masks remain per task, matching Linux's thread signal state.
 *
 */

#ifndef _KERNEL_SIGNAL_H
#define _KERNEL_SIGNAL_H
#ifdef __cplusplus
extern "C"{
#endif
typedef struct signal_state signal_state;
typedef struct signal_handlers signal_handlers;
struct task;
struct perm_cred;

#define SIGHUP     1
#define SIGINT     2
#define SIGQUIT    3
#define SIGILL     4
#define SIGTRAP    5
#define SIGABRT    6
#define SIGBUS     7
#define SIGFPE     8
#define SIGKILL    9
#define SIGUSR1   10
#define SIGSEGV   11
#define SIGUSR2   12
#define SIGPIPE   13
#define SIGALRM   14
#define SIGTERM   15
#define SIGSTKFLT 16
#define SIGCHLD   17
#define SIGCONT   18
#define SIGSTOP   19
#define SIGTSTP   20
#define SIGTTIN   21
#define SIGTTOU   22
#define SIGURG    23
#define SIGXCPU   24
#define SIGXFSZ   25
#define SIGVTALRM 26
#define SIGPROF   27
#define SIGWINCH  28
#define SIGIO     29
#define SIGPWR    30
#define SIGSYS    31

// both supported ABIs have 64 signals; the kernel keeps the mask normalized
#define NSIG 64
#define sigmask(_s) (ULL(1)<<((_s)-1))

#define SIG_DFL 0
#define SIG_IGN 1
#define SIG_ERR (-1)

// sigprocmask
#define SIG_BLOCK   0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2

// sa_flags
#define SA_NOCLDSTOP 0x00000001
#define SA_NOCLDWAIT 0x00000002
#define SA_SIGINFO   0x00000004
#define SA_RESTORER  0x04000000
#define SA_ONSTACK   0x08000000
#define SA_RESTART   0x10000000
#define SA_NODEFER   0x40000000
#define SA_RESETHAND 0x80000000

#define SS_ONSTACK 1
#define SS_DISABLE 2
#define SS_AUTODISARM (1U<<31)
#define SIGNAL_STACK_MIN 8192U

// si_code values, the ones a fault can produce
#define SI_USER      0
#define SI_KERNEL    0x80
#define SEGV_MAPERR  1
#define SEGV_ACCERR  2
#define BUS_ADRALN   1
#define BUS_ADRERR   2
#define ILL_ILLOPC   1
#define FPE_INTDIV   1
#define FPE_FLTDIV   3
#define FPE_FLTOVF   4
#define FPE_FLTUND   5
#define FPE_FLTRES   6
#define FPE_FLTINV   7
#define FPE_FLTUNK  14
#define TRAP_BRKPT   1
// and those of a SIGCHLD: none is CLD_DUMPED (3), as no core is ever written
#define CLD_EXITED    1
#define CLD_KILLED    2
#define CLD_STOPPED   5
#define CLD_CONTINUED 6

#if defined(HAVE_uint64_t)&&defined(HAVE_int32_t)
/*
 * Normalized in-kernel action. syscall_signal.c translates the native 20-byte
 * ARM or 32-byte AArch64 user structure at the syscall boundary.
 */
struct k_sigaction{
	uint64_t handler;
	uint64_t flags;
	uint64_t restorer;
	uint64_t mask;
};
#define HAVE_k_sigaction

/*
 * siginfo_t as far as anything here fills it in. Linux pads it to 128 bytes;
 * AArch64 aligns the payload union at byte 16 while ARM starts it at byte 12.
 */
struct k_siginfo{
	int32_t si_signo;
	int32_t si_errno;
	int32_t si_code;
	#if __SIZEOF_POINTER__==8
	int32_t _pad0;
	#endif
	union{
		#if __SIZEOF_POINTER__==4
		char _pad[116];
		#else
		char _pad[112];
		#endif
		struct{
			int32_t si_pid;
			int32_t si_uid;
		}kill;
		struct{
			int32_t si_pid;
			int32_t si_uid;
			int32_t si_status;
		}child;
		struct{
			#if __SIZEOF_POINTER__==4
			uint32_t si_addr;
			#else
			uint64_t si_addr;
			#endif
		}fault;
	};
};
#define HAVE_k_siginfo
#endif

#if defined(HAVE_k_sigaction)&&defined(HAVE_k_siginfo)&&defined(HAVE_spinlock)
struct signal_handlers{
	spinlock lock;
	int refs;
	// how often the action of SIGCHLD was set: under lock, and read without it
	uint64_t child_action_seq;
	struct k_sigaction action[NSIG];
};
#define HAVE_signal_handlers

struct signal_state{
	spinlock lock;
	// one bit per signal, bit 0 is signal 1
	uint64_t pending;
	uint64_t blocked;
	uint64_t saved_blocked;
	bool restore_blocked;
	uintn_t alt_sp,alt_size;
	uint32_t alt_flags;
	/*
	 * Standard signals are not queued: a second SIGSEGV before the first
	 * is taken replaces its siginfo rather than adding to a list. That is
	 * exactly what POSIX specifies for the non realtime range.
	 */
	/*
	 * Its table of actions, which exec replaces. Set with a release store,
	 * under signal_handlers_ref_lock once others can see this. That lock is
	 * what a reference is taken under; without it, only an acquire load may
	 * read this, to compare it with a table that is held already.
	 */
	signal_handlers*handlers;
	struct k_siginfo info[NSIG];
	/*
	 * A signal to a group reaches a process whose fork is under way and the
	 * child both, as if it came just after the fork: fork_pending is what
	 * the child starts with. group_sent are the pending ones sent to a group,
	 * and group_walk the last walk that sent each here or to who forked this.
	 */
	bool forking;
	uint64_t fork_pending;
	uint64_t group_sent;
	uint64_t group_walk[NSIG];
};
#define HAVE_signal_state
#endif

#if defined(HAVE_bool)&&defined(HAVE_uint64_t)
// kernel/task/signal.c: per task state, created with the process
extern signal_state*signal_state_new(void);
extern signal_state*signal_state_clone(signal_state*src);
extern signal_state*signal_state_share_handlers(signal_state*src);
/* Pin one action table so its lock and storage stay paired while in use. */
extern signal_handlers*signal_state_handlers_get(signal_state*s);
extern void signal_state_handlers_put(signal_handlers*handlers);
// sets the action of a signal that may have one, the lock of the table held
extern void signal_action_set_locked(signal_handlers*handlers,int sig,const struct k_sigaction*action);
/* Allocate, install and discard a private table for exec without failing late. */
extern int signal_state_handlers_prepare(signal_state*s,signal_handlers**out);
extern void signal_state_handlers_install(signal_state*s,signal_handlers*prepared);
extern void signal_state_handlers_discard(signal_handlers*prepared);
#ifdef CONFIG_SCHED_SELFTEST
extern signal_state*signal_state_handlers_test_fail_state;
#endif
extern void signal_state_free(signal_state*s);

// reset caught dispositions after execve; blocked and pending signals survive
extern void signal_state_exec(signal_state*s);

/*
 * kernel/task/signal.c: is there a signal this task cannot ignore waiting
 * for it? This is what makes a sleep interruptible, so it deliberately
 * ignores the handler: a blocked signal does not interrupt, an unblocked one
 * does even if its action is to terminate.
 */
extern bool signal_pending(struct task*t);
extern bool signal_pending_return(struct task*t);
/*
 * Whether a signal pending and not blocked does something once delivered:
 * one that would only be ignored, as a blocked SIGCHLD a sigsuspend lets
 * through, is dropped here instead.
 */
extern bool signal_pending_effective(struct task*t);
extern bool signal_pending_fatal(struct task*t);
// whether t blocks or ignores sig
extern bool signal_is_held(struct task*t,int sig);
/*
 * Whether t ignores SIGCHLD or set SA_NOCLDWAIT: its children are reaped as
 * they end, not kept for it. Asking takes the locks of its actions, so it is
 * done without sched_lock. Whether the answer still holds takes no lock, and
 * is looked at with sched_lock held. The answer is let go of with done.
 */
typedef struct signal_autoreap{
	signal_handlers*handlers;
	uint64_t seq;
	bool reaped;
}signal_autoreap;
extern void signal_autoreap_ask(struct task*t,signal_autoreap*answer);
extern bool signal_autoreap_holds(const struct task*t,const signal_autoreap*answer);
extern void signal_autoreap_done(signal_autoreap*answer);
// whether t is sent SIGCHLD for a child that stops or continues, which SA_NOCLDSTOP asks not to be
extern bool signal_child_stops_wanted(struct task*t);
// what init takes with no handler for it: a fault of its own, and the kernel's SIGKILL
extern bool signal_init_forced(int sig,int code);
extern void signal_defer_mask_restore(struct task*t,uint64_t saved);
extern void signal_restore_deferred_mask(struct task*t);

/*
 * kernel/task/signal.c: post a signal to a task. Returns 0 or a positive
 * errno. Wakes the target if it is in an interruptible sleep.
 */
extern int signal_send(struct task*t,int sig,int code,uint64_t addr);
/* SI_USER with no sender identity, as Linux SEND_SIG_NOINFO. */
extern int signal_send_noinfo(struct task*t,int sig);
/* A process-directed charge, which may pick a live thread after the leader ends. */
extern int signal_send_process(struct task*t,int sig,int code,uint64_t addr);
// sig to parent, SIGCHLD or what child was cloned with, which says what became of child
extern int signal_send_child(struct task*parent,struct task*child,int sig,int code,int status);
extern bool signal_may_send(const struct task*sender,const struct task*target,int sig);

// send to every live process in a process group: 0 when one got it, or a positive errno
extern int signal_send_pgrp(int pgid,int sig);

/*
 * Around the making of a child by parent, the current task. Begin first takes
 * the signals to many now being sent that are yet to reach parent, so whoever
 * sends them need not look for the child. From then on, if the child is a
 * process, those to its group are kept for it too. Commit gives them to it as
 * it becomes one of the tasks, sched_lock held; parent is NULL for a thread,
 * or a task no other forked.
 */
extern void signal_fork_begin(struct task*parent,struct task*child,bool process);
extern void signal_fork_commit_locked(struct task*parent,struct task*child);
extern void signal_fork_cancel(struct task*parent);

#if defined(HAVE_wait_queue)
/*
 * kernel/task/signal/core.c: woken whenever a signal is posted to anyone,
 * for signalfd, with signal_readers_lock held. A reader waits guarded by
 * that lock, never by its signal_state's, which signal_pending takes.
 */
extern wait_queue signal_readers;
extern spinlock signal_readers_lock;
#endif

/*
 * Whether sender may signal t, as POSIX says: root, a process of the same
 * real or effective user as t's real or saved one, or SIGCONT in its session.
 */
extern int signal_check_permission(const struct task*sender,const struct task*t,int sig);
extern bool signal_may_send_cred(const struct perm_cred*sender,
	const struct task*t,int sig);

/*
 * kill(2) for groups: every process in pgid, or with pgid 0 every one but
 * init and sender's, that sender may signal. 0 when one got it, EPERM when
 * none could, ESRCH when there was none.
 */
extern int signal_kill_many(pid_t pgid,int sig,struct task*sender,bool global);

/*
 * kernel/task/signal.c: post a signal to the current task from a fault. The
 * caller has already decided the fault is the process's fault.
 */
extern int signal_raise(int sig,int code,uint64_t addr);

// kernel/task/signal.c: what the kernel does with a signal nobody handles
extern bool signal_default_is_ignore(int sig);
extern bool signal_default_is_fatal(int sig);

#if defined(HAVE_mm_struct)
/*
 * kernel/task/signal.c: map the signal trampoline into a new address space.
 * There is no vDSO, so a handler needs somewhere to return through: this is
 * one page holding the native rt_sigreturn stub, which is installed as the
 * handler return address. It survives fork because mm_clone copies every
 * region.
 */
extern int signal_setup_mm(mm_struct*mm);
#endif
#endif

#if defined(HAVE_cpu_context)
/*
 * kernel/task/signal.c: deliver at most one pending signal, called on the
 * way back to user mode. Returns true when a handler was installed into the
 * context, false when there was nothing to do. May not return at all, if the
 * default action was to terminate the process.
 */
extern bool signal_deliver(cpu_context*ctx);
#endif

#ifdef __cplusplus
}
#endif
#endif
