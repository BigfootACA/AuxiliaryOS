/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<context.h>
#include<kernel/core/initdata.h>
#include<kernel/core/sections.h>
#include<kernel/task/restart.h>
#include<kernel/task/signal.h>
#include<kernel/task/syscall.h>
#include<kernel/task/task.h>

#define ARM_PSR_T (1U<<5)

// the number and arguments of the call that ctx is about to make
static void restart_registers(task_restart*r,const cpu_context*ctx){
#if defined(HAVE_cpu_context_aarch64)
	const cpu_context_aarch64*c=&ctx->arm64;
	r->nr=c->x8;
	r->args[0]=c->x0,r->args[1]=c->x1,r->args[2]=c->x2;
	r->args[3]=c->x3,r->args[4]=c->x4,r->args[5]=c->x5;
#elif defined(HAVE_cpu_context_arm)
	const cpu_context_arm*c=&ctx->arm;
	r->nr=c->r7;
	r->args[0]=c->r0,r->args[1]=c->r1,r->args[2]=c->r2;
	r->args[3]=c->r3,r->args[4]=c->r4,r->args[5]=c->r5;
#elif defined(HAVE_cpu_context_x86_64)
	const cpu_context_x86_64*c=&ctx->x86_64;
	r->nr=c->rax;
	r->args[0]=c->rdi,r->args[1]=c->rsi,r->args[2]=c->rdx;
	r->args[3]=c->r10,r->args[4]=c->r8,r->args[5]=c->r9;
#elif defined(HAVE_cpu_context_riscv)
	r->nr=ctx->riscv.gregs[17];
	for(unsigned i=0;i<SYSCALL_RESTART_ARGS;i++)r->args[i]=ctx->riscv.gregs[10+i];
#else
	(void)r;(void)ctx;
#endif
}

static void restart_record(task_restart*r,const cpu_context*ctx){
#if defined(HAVE_cpu_context_aarch64)
	r->after=ctx->arm64.elr,r->at=r->after-4;
#elif defined(HAVE_cpu_context_arm)
	r->after=ctx->arm.pc,r->at=r->after-(ctx->arm.spsr&ARM_PSR_T?2:4);
#elif defined(HAVE_cpu_context_x86_64)
	// both syscall and int $0x80 are of two bytes
	r->after=ctx->x86_64.rip,r->at=r->after-2;
#elif defined(HAVE_cpu_context_riscv)
	// pc is moved past the ecall only once the call is over
	r->at=ctx->riscv.sepc,r->after=r->at+4;
#endif
	restart_registers(r,ctx);
}

static bool restart_same_call(const task_restart*a,const task_restart*b){
	return a->nr==b->nr&&!memcmp(a->args,b->args,sizeof(a->args));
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
	ctx->arm64.elr=r->at,ctx->arm64.x0=r->args[0];
#elif defined(HAVE_cpu_context_arm)
	ctx->arm.pc=r->at,ctx->arm.r0=r->args[0];
#elif defined(HAVE_cpu_context_x86_64)
	// the first argument has a register of its own, the number shares that of the result
	ctx->x86_64.rip=r->at,ctx->x86_64.rax=r->nr;
#elif defined(HAVE_cpu_context_riscv)
	ctx->riscv.pc=r->at,ctx->riscv.gregs[10]=r->args[0];
#else
	(void)r;(void)ctx;
#endif
}

// ctx is back at the call: have it past that again, failed with EINTR
static void restart_give_up(const task_restart*r,cpu_context*ctx){
	task_restart now={0};
	restart_registers(&now,ctx);
	if(!restart_same_call(r,&now))return;
#if defined(HAVE_cpu_context_aarch64)
	if(ctx->arm64.elr==r->at)ctx->arm64.elr=r->after,ctx->arm64.x0=(uintn_t)-EINTR;
#elif defined(HAVE_cpu_context_arm)
	if(ctx->arm.pc==r->at)ctx->arm.pc=r->after,ctx->arm.r0=(uintn_t)-EINTR;
#elif defined(HAVE_cpu_context_x86_64)
	if(ctx->x86_64.rip==r->at)ctx->x86_64.rip=r->after,ctx->x86_64.rax=(uintn_t)-EINTR;
#elif defined(HAVE_cpu_context_riscv)
	if(ctx->riscv.pc==r->at)ctx->riscv.pc=r->after,ctx->riscv.gregs[10]=(uintn_t)-EINTR;
#endif
}

int syscall_restart_mark(syscall_restart kind){
	task*t=task_current();
	if(t)t->restart.kind=kind;
	return EINTR;
}

int syscall_restart_mark_deadline(uint64_t deadline){
	task*t=task_current();
	if(t)t->restart.deadline=deadline;
	return syscall_restart_mark(SYSCALL_RESTART_DEADLINE);
}

bool syscall_restart_resume(uint64_t*deadline){
	task*t=task_current();
	if(likely(!t||!t->restart.resumed))return false;
	t->restart.resumed=false;
	*deadline=t->restart.deadline;
	return true;
}

void syscall_restart_forget(void){
	task*t=task_current();
	if(t)t->restart.kind=SYSCALL_RESTART_NONE;
}

void syscall_restart_clear(task*t){
	task_restart*r=&t->restart;
	r->kind=SYSCALL_RESTART_NONE;
	r->interrupted=false;
	// only the very next call takes up the wait, whether or not it is let in
	r->resumed=r->resumable;
	r->resumable=false;
}

void syscall_restart_begin(task*t,const cpu_context*ctx){
	task_restart*r=&t->restart,left;
	if(likely(!r->resumed)){
		restart_record(r,ctx);
		return;
	}
	left=*r;
	restart_record(r,ctx);
	r->resumed=left.at==r->at&&restart_same_call(&left,r);
}

void syscall_restart_end(task*t,const cpu_context*ctx){
	t->restart.interrupted=t->restart.kind!=SYSCALL_RESTART_NONE&&restart_result(ctx)==-EINTR;
}

void syscall_restart_handler(task*t,cpu_context*ctx,uint64_t flags){
	task_restart*r=&t->restart;
	if(unlikely(r->resumable)){
		// it came between going back and making the call
		r->resumable=false;
		restart_give_up(r,ctx);
		return;
	}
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
	if(!restart_matches(r,ctx))return;
	restart_rewind(r,ctx);
	r->resumable=r->kind==SYSCALL_RESTART_DEADLINE;
}

// what Linux has a program go back to; nothing here does, so there is no wait to take up
static intn_t sys_restart_syscall(
	uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	(void)a0;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	return -EINTR;
}
REGISTER_SYSCALL(restart_syscall,SYS_restart_syscall,"restart_syscall",sys_restart_syscall);
