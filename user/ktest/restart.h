/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KTEST_RESTART_H
#define _KTEST_RESTART_H
#include<stdbool.h>
#include<stdint.h>
#include<sys/syscall.h>
#include<sys/types.h>

#ifndef SYS_futex
#if WORD_SIZE==4
#define SYS_futex 240
#elif defined(__x86_64__)
#define SYS_futex 202
#else
#define SYS_futex 98
#endif
#endif

// the ones with a struct timespec as programs have it
#if WORD_SIZE==4
#define NR_ppoll 414
#define NR_pselect6 SYS_pselect6_time64
#elif defined(__x86_64__)
#define NR_ppoll 271
#define NR_pselect6 SYS_pselect6
#else
#define NR_ppoll 73
#define NR_pselect6 SYS_pselect6
#endif

#define FUTEX_WAIT 0
#define FUTEX_WAKE 1
#define FUTEX_WAIT_BITSET 9

#define RESTART_FILL_SIZE (1U<<20)

// what the caller and the one that signals it both see
typedef struct restart_shared{
	volatile unsigned ready,handled;
	// never changes, only waited on
	int word;
	// what a call with a time returned, how much of it was left, and when it began and ended
	volatile long result,again;
	volatile int64_t left,started,ended;
	char fill[RESTART_FILL_SIZE];
}restart_shared;

extern restart_shared*restart_shared_new(void);

// has the handler, which counts itself, run on sig
extern void restart_catch(restart_shared*shared,int sig,int flags);

// the state letter of a process, 0 when there is none
extern char restart_state(pid_t pid);
// whether pid blocks, or ends, in time
extern bool restart_settles(pid_t pid);
extern bool restart_reaches(volatile unsigned*value,unsigned want);
extern bool restart_stop_continue(pid_t pid);

typedef struct restart_case{
	int call;
	// the one the call is on, the one it is let go on by, and one more; closed in the end unless negative
	int fd,other,extra;
	pid_t pid;
}restart_case;

typedef struct restart_ops{
	bool(*open)(restart_case*c);
	// sets ready and makes the call, in a process of its own: 0 once what it waited for came
	long(*call)(const restart_case*c);
	bool(*release)(const restart_case*c);
}restart_ops;

// what a call returned after some signals to a handler with those flags or, without one, stops
extern long restart_interrupt(restart_shared*shared,const restart_ops*ops,int call,bool handler,int flags);
// that it goes on after stops and a handler with SA_RESTART, and fails after one without
extern void restart_check(restart_shared*shared,const restart_ops*ops,int call,const char*name);
#endif
