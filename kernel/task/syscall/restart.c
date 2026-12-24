/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<context.h>
#include<kernel/task/restart.h>
#include<kernel/task/signal.h>
#include<kernel/task/task.h>

#define ARM_PSR_T (1U<<5)

static void restart_record(task_restart*r,const cpu_context*ctx){
#if defined(HAVE_cpu_context_aarch64)
	r->after=ctx->arm64.elr,r->at=r->after-4;
	r->nr=ctx->arm64.x8,r->arg=ctx->arm64.x0;
#elif defined(HAVE_cpu_context_arm)
	r->after=ctx->arm.pc,r->at=r->after-(ctx->arm.spsr&ARM_PSR_T?2:4);
	r->nr=ctx->arm.r7,r->arg=ctx->arm.r0;
#elif defined(HAVE_cpu_context_x86_64)
	// both syscall and int $0x80 are of two bytes
	r->after=ctx->x86_64.rip,r->at=r->after-2;
	r->nr=ctx->x86_64.rax,r->arg=ctx->x86_64.rdi;
#elif defined(HAVE_cpu_context_riscv)
	// pc is moved past the ecall only once the call is over
	r->at=ctx->riscv.sepc,r->after=r->at+4;
	r->nr=ctx->riscv.gregs[17],r->arg=ctx->riscv.gregs[10];
#else
	(void)r;(void)ctx;
#endif
}

static intn_t restart_result(const cpu_context*ctx){
#if defined(HAVE_cpu_context_aarch64)
	return (intn_t)ctx->arm64.x0;
#elif defined(HAVE_cpu_context_arm)
	return (intn_t)ctx->arm.r0;
#elif defined(HAVE_cpu_context_x86_64)
	return (intn_t)ctx->x86_64.rax;
#elif defined(HAVE_cpu_context_riscv)
	return (intn_t)ctx->riscv.gregs[10];
#else
	(void)ctx;
	return 0;
#endif
}

// whether ctx is still what the interrupted call left, which a debugger may have changed
static bool restart_matches(const task_restart*r,const cpu_context*ctx){
	if(restart_result(ctx)!=-EINTR)return false;
#if defined(HAVE_cpu_context_aarch64)
	return ctx->arm64.elr==r->after&&ctx->arm64.x8==r->nr;
#elif defined(HAVE_cpu_context_arm)
	return ctx->arm.pc==r->after&&ctx->arm.r7==r->nr;
#elif defined(HAVE_cpu_context_x86_64)
	return ctx->x86_64.rip==r->after;
#elif defined(HAVE_cpu_context_riscv)
	return ctx->riscv.pc==r->after&&ctx->riscv.gregs[17]==r->nr;
#else
	(void)r;
	return false;
#endif
}

static void restart_rewind(const task_restart*r,cpu_context*ctx){
#if defined(HAVE_cpu_context_aarch64)
	ctx->arm64.elr=r->at,ctx->arm64.x0=r->arg;
#elif defined(HAVE_cpu_context_arm)
	ctx->arm.pc=r->at,ctx->arm.r0=r->arg;
#elif defined(HAVE_cpu_context_x86_64)
	// the first argument has a register of its own, the number shares that of the result
	ctx->x86_64.rip=r->at,ctx->x86_64.rax=r->nr;
#elif defined(HAVE_cpu_context_riscv)
	ctx->riscv.pc=r->at,ctx->riscv.gregs[10]=r->arg;
#else
	(void)r;(void)ctx;
#endif
}

int syscall_restart_mark(syscall_restart kind){
	task*t=task_current();
	if(t)t->restart.kind=kind;
	return EINTR;
}

void syscall_restart_forget(void){
	task*t=task_current();
	if(t)t->restart.kind=SYSCALL_RESTART_NONE;
}

void syscall_restart_clear(task*t){
	t->restart.kind=SYSCALL_RESTART_NONE;
	t->restart.interrupted=false;
}

void syscall_restart_begin(task*t,const cpu_context*ctx){
	restart_record(&t->restart,ctx);
}

void syscall_restart_end(task*t,const cpu_context*ctx){
	t->restart.interrupted=t->restart.kind!=SYSCALL_RESTART_NONE&&restart_result(ctx)==-EINTR;
}

void syscall_restart_handler(task*t,cpu_context*ctx,uint64_t flags){
	task_restart*r=&t->restart;
	if(likely(!r->interrupted))return;
	r->interrupted=false;
	if(!restart_matches(r,ctx))return;
	if(r->kind==SYSCALL_RESTART_NOINTR||(r->kind==SYSCALL_RESTART_SYS&&has_bit(flags,SA_RESTART)))
		restart_rewind(r,ctx);
}

void syscall_restart_finish(task*t,cpu_context*ctx){
	task_restart*r=t?&t->restart:NULL;
	if(likely(!r||!r->interrupted))return;
	r->interrupted=false;
	if(restart_matches(r,ctx))restart_rewind(r,ctx);
}
