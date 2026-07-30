/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Signals
 *
 * The numbers, the masks and the frame layout are the Linux aarch64 ones,
 * because the syscall layer already is that ABI and a program built for
 * Linux installs handlers with these structures.
 *
 * There is no thread group here: one task is one process, so a signal sent
 * to a pid is delivered to exactly one task.
 *
 */

#ifndef _KERNEL_SIGNAL_H
#define _KERNEL_SIGNAL_H
#ifdef __cplusplus
extern "C"{
#endif
typedef struct signal_state signal_state;
struct task;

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

// aarch64 has 64 signals and a 64 bit sigset_t, so one word is the whole mask
#define NSIG 64
#define sigmask(_s) (UL(1)<<((_s)-1))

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
#define TRAP_BRKPT   1

#if defined(HAVE_uint64_t)&&defined(HAVE_int32_t)
/*
 * The kernel ABI struct sigaction for aarch64. Note the restorer: arm64
 * defines SA_RESTORER for AArch32 compatibility, which makes the generic
 * header emit the field, so this really is 32 bytes and not 24. glibc and
 * musl do not set the flag on aarch64 and rely on the kernel's trampoline
 * instead, so both paths have to work.
 */
struct k_sigaction{
	uint64_t handler;
	uint64_t flags;
	uint64_t restorer;
	uint64_t mask;
};
#define HAVE_k_sigaction

/*
 * siginfo_t as far as anything here fills it in. Linux pads it to 128 bytes
 * and the union that follows si_code is architecture independent for the
 * members below.
 */
struct k_siginfo{
	int32_t si_signo;
	int32_t si_errno;
	int32_t si_code;
	int32_t _pad0;
	union{
		char _pad[112];
		struct{
			int32_t si_pid;
			int32_t si_uid;
		}kill;
		struct{
			uint64_t si_addr;
		}fault;
	};
};
#define HAVE_k_siginfo
#endif

#if defined(HAVE_k_sigaction)&&defined(HAVE_k_siginfo)&&defined(HAVE_spinlock)
struct signal_state{
	spinlock lock;
	// one bit per signal, bit 0 is signal 1
	uint64_t pending;
	uint64_t blocked;
	/*
	 * Standard signals are not queued: a second SIGSEGV before the first
	 * is taken replaces its siginfo rather than adding to a list. That is
	 * exactly what POSIX specifies for the non realtime range.
	 */
	struct k_sigaction action[NSIG];
	struct k_siginfo info[NSIG];
};
#define HAVE_signal_state
#endif

#if defined(HAVE_bool)&&defined(HAVE_uint64_t)
// kernel/task/signal.c: per task state, created with the process
extern signal_state*signal_state_new(void);
extern signal_state*signal_state_clone(signal_state*src);
extern void signal_state_free(signal_state*s);

// reset caught dispositions and pending signals after a successful execve
extern void signal_state_exec(signal_state*s);

/*
 * kernel/task/signal.c: is there a signal this task cannot ignore waiting
 * for it? This is what makes a sleep interruptible, so it deliberately
 * ignores the handler: a blocked signal does not interrupt, an unblocked one
 * does even if its action is to terminate.
 */
extern bool signal_pending(struct task*t);

/*
 * kernel/task/signal.c: post a signal to a task. Returns 0 or a positive
 * errno. Wakes the target if it is in an interruptible sleep.
 */
extern int signal_send(struct task*t,int sig,int code,uint64_t addr);

// send to every live process in a process group, returning a positive errno
extern int signal_send_pgrp(int pgid,int sig);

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
 * one page holding "mov x8,#139; svc #0", which is what x30 is set to before
 * a handler runs. It must survive fork, and it does, because mm_clone copies
 * every region.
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
