/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */
#ifndef _SIGNAL_H
#define _SIGNAL_H
#include<stdint.h>
#include<sys/types.h>
typedef int sig_atomic_t;
#define SIGHUP 1
#define SIGINT 2
#define SIGQUIT 3
#define SIGILL 4
#define SIGTRAP 5
#define SIGABRT 6
#define SIGBUS 7
#define SIGFPE 8
#define SIGKILL 9
#define SIGUSR1 10
#define SIGSEGV 11
#define SIGUSR2 12
#define SIGPIPE 13
#define SIGALRM 14
#define SIGTERM 15
#define SIGSTKFLT 16
#define SIGCHLD 17
#define SIGCONT 18
#define SIGSTOP 19
#define SIGTSTP 20
#define SIGTTIN 21
#define SIGTTOU 22
#define SIGURG 23
#define SIGXCPU 24
#define SIGXFSZ 25
#define SIGVTALRM 26
#define SIGPROF 27
#define SIGWINCH 28
#define SIGIO 29
#define SIGPWR 30
#define SIGSYS 31
#define SIG_DFL ((void(*)(int))0)
#define SIG_IGN ((void(*)(int))1)
#define SIG_ERR ((void(*)(int))-1)
// sigaction flags use Linux numbers.
#define SA_NOCLDSTOP 0x00000001
#define SA_NOCLDWAIT 0x00000002
#define SA_SIGINFO   0x00000004
#define SA_ONSTACK   0x08000000
#define SA_RESTART   0x10000000
#define SA_NODEFER   0x40000000
#define SA_RESETHAND 0x80000000
#define SIG_BLOCK 0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2
#if __SIZEOF_POINTER__==4
typedef struct sigset_t{
	uint32_t bits[2];
}sigset_t;
#else
typedef uint64_t sigset_t;
#endif

typedef struct __siginfo{
	int32_t si_signo,si_errno,si_code;
#if __SIZEOF_POINTER__==8
	int32_t _pad;
#endif
	union{
		uintptr_t si_addr;
		struct{pid_t si_pid;uid_t si_uid;int si_status;};
#if __SIZEOF_POINTER__==8
		char _padding[112];
#else
		char _padding[116];
#endif
	};
}siginfo_t;
_Static_assert(sizeof(siginfo_t)==128,"siginfo ABI size mismatch");

typedef struct{
	void*ss_sp;
	int ss_flags;
	size_t ss_size;
}stack_t;
#define SS_ONSTACK 1
#define SS_DISABLE 2
#define SS_AUTODISARM (1U<<31)
#define MINSIGSTKSZ 8192
#define SIGSTKSZ 65536
#define SI_USER      0
#define SI_KERNEL    0x80
#define SEGV_MAPERR 1
#define SEGV_ACCERR 2
#define BUS_ADRALN  1
#define BUS_ADRERR  2
#define ILL_ILLOPC  1
#define FPE_INTDIV  1
#define FPE_FLTDIV  3
#define FPE_FLTOVF  4
#define FPE_FLTUND  5
#define FPE_FLTRES  6
#define FPE_FLTINV  7
#define FPE_FLTUNK 14
#define TRAP_BRKPT  1

struct sigaction{
	union{
		void(*sa_handler)(int);
		void(*sa_sigaction)(int,struct __siginfo*,void*);
	};
	uintptr_t sa_flags;
	void(*sa_restorer)(void);
	sigset_t sa_mask;
};
#if __SIZEOF_POINTER__==4
_Static_assert(sizeof(sigset_t)==8,"ARM sigset_t ABI size mismatch");
_Static_assert(sizeof(struct sigaction)==20,"ARM sigaction ABI size mismatch");
#else
_Static_assert(sizeof(struct sigaction)==32,"AArch64 sigaction ABI size mismatch");
#endif
extern int kill(pid_t pid,int sig);
extern void(*signal(int sig,void(*handler)(int)))(int);
extern int sigaction(int sig,const struct sigaction*act,struct sigaction*old);
extern int sigaltstack(const stack_t*stack,stack_t*old);
extern int sigprocmask(int how,const sigset_t*set,sigset_t*old);
extern int sigemptyset(sigset_t*set);
extern int sigfillset(sigset_t*set);
extern int sigaddset(sigset_t*set,int sig);
extern int sigdelset(sigset_t*set,int sig);
extern int sigismember(const sigset_t*set,int sig);
extern int sigsuspend(const sigset_t*mask);
extern int raise(int sig);
extern char*strsignal(int sig);
#endif
