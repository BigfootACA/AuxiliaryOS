/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * System calls a signal interrupted, made again
 *
 * A call that waited in vain, and did nothing yet, says on its way out that
 * it may be made again. It fails with EINTR all the same, which is what the
 * audit and debuggers see. Once it is known what the signal does, either that
 * is what the program gets, or it goes back to the instruction of the call.
 *
 * One that waits for a time goes back too, and the same call made right then
 * takes up the wait it left. Linux has restart_syscall made in its place, so
 * that a tracer sees that one there and the call itself here.
 */

#ifndef _KERNEL_TASK_RESTART_H
#define _KERNEL_TASK_RESTART_H
#include<stdint.h>
#include<stdbool.h>
#include<context.h>
#include<kernel/task/context.h>
#ifdef __cplusplus
extern "C"{
#endif

struct task;

typedef enum syscall_restart{
	SYSCALL_RESTART_NONE,
	// unless a handler without SA_RESTART ran, as Linux ERESTARTSYS
	SYSCALL_RESTART_SYS,
	// whatever ran, as Linux ERESTARTNOINTR
	SYSCALL_RESTART_NOINTR,
	// unless a handler ran, as Linux ERESTARTNOHAND
	SYSCALL_RESTART_NOHAND,
	// the same, to end when it would have, as Linux ERESTART_RESTARTBLOCK
	SYSCALL_RESTART_DEADLINE,
}syscall_restart;

#define SYSCALL_RESTART_ARGS 6

typedef struct task_restart{
	// what the call under way asks for
	syscall_restart kind;
	// it is over, failed with EINTR, and nothing was decided yet
	bool interrupted;
	// the program went back to it, and is about to take up its wait
	bool resumable;
	// the call under way is that one
	bool resumed;
	// the call as it was made: its instruction and the one after it, its number and arguments
	uintn_t at,after,nr,args[SYSCALL_RESTART_ARGS];
	// when its wait is to end, by timer_read_milliseconds()
	uint64_t deadline;
}task_restart;

/*
 * The call under way of the current task may be made again if it returns
 * EINTR. Returns EINTR. Only for a call that has had no effect yet.
 */
extern int syscall_restart_mark(syscall_restart kind);
// the same, SYSCALL_RESTART_DEADLINE, for a call that asks syscall_restart_resume() first
extern int syscall_restart_mark_deadline(uint64_t deadline);
// whether the call under way takes up a wait, and until when
extern bool syscall_restart_resume(uint64_t*deadline);
// what the call under way did so far does not count, for one that makes others inside
extern void syscall_restart_forget(void);

// around each call: after seccomp let it in, and with its result in ctx
extern void syscall_restart_clear(struct task*t);
extern void syscall_restart_begin(struct task*t,const cpu_context*ctx);
extern void syscall_restart_end(struct task*t,const cpu_context*ctx);

// a handler with these SA_ flags is about to be entered: ctx becomes what it returns to
extern void syscall_restart_handler(struct task*t,cpu_context*ctx,uint64_t flags);
// ctx is about to go on in user mode, with no handler entered since the call
extern void syscall_restart_finish(struct task*t,cpu_context*ctx);

#ifdef __cplusplus
}
#endif
#endif
