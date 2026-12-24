/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* What the registers become around a system call that a signal interrupted, at the moments no program can choose. */
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<context.h>
#include<kernel/core/log.h>
#include<kernel/task/restart.h>
#include<kernel/task/signal.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include"../../task/task.h"

#undef TAG
#define TAG "syscall-restart"
#define CALL_AT 0x10000
#define CALL_NR 77
#define CALL_ARG 100
#define DEADLINE 123456789
#define ARM_PSR_T (1U<<5)

#if defined(HAVE_cpu_context_x86_64)
#define CALL_LENGTH 2
#else
#define CALL_LENGTH 4
#endif

static unsigned failed;
// each is too large for the stack: of the interrupted call, and of the next one
static cpu_context context,next;

static void check(bool ok,const char*what){
	if(ok)return;
	failed++;
	log_error("FAIL: %s",what);
}

// the registers as the call begins
static void context_call(cpu_context*c,unsigned length,uintn_t last){
	memzero(c,sizeof(*c));
#if defined(HAVE_cpu_context_aarch64)
	c->arm64.elr=CALL_AT+length,c->arm64.x8=CALL_NR;
	c->arm64.x0=CALL_ARG,c->arm64.x5=last;
#elif defined(HAVE_cpu_context_arm)
	c->arm.pc=CALL_AT+length,c->arm.r7=CALL_NR;
	c->arm.spsr=length==2?ARM_PSR_T:0;
	c->arm.r0=CALL_ARG,c->arm.r5=last;
#elif defined(HAVE_cpu_context_x86_64)
	c->x86_64.rip=CALL_AT+length,c->x86_64.rax=CALL_NR;
	c->x86_64.rdi=CALL_ARG,c->x86_64.r9=last;
#elif defined(HAVE_cpu_context_riscv)
	c->riscv.sepc=c->riscv.pc=CALL_AT,c->riscv.gregs[17]=CALL_NR;
	c->riscv.gregs[10]=CALL_ARG,c->riscv.gregs[15]=last;
#endif
}

// and as it returns
static void context_return(cpu_context*c,intn_t result){
#if defined(HAVE_cpu_context_aarch64)
	c->arm64.x0=(uintn_t)result;
#elif defined(HAVE_cpu_context_arm)
	c->arm.r0=(uintn_t)result;
#elif defined(HAVE_cpu_context_x86_64)
	c->x86_64.rax=(uintn_t)result;
#elif defined(HAVE_cpu_context_riscv)
	c->riscv.pc=CALL_AT+4,c->riscv.gregs[10]=(uintn_t)result;
#endif
}

// the call is about to be made again as it was
static bool context_at_call(const cpu_context*c){
#if defined(HAVE_cpu_context_aarch64)
	return c->arm64.elr==CALL_AT&&c->arm64.x0==CALL_ARG&&c->arm64.x8==CALL_NR;
#elif defined(HAVE_cpu_context_arm)
	return c->arm.pc==CALL_AT&&c->arm.r0==CALL_ARG&&c->arm.r7==CALL_NR;
#elif defined(HAVE_cpu_context_x86_64)
	return c->x86_64.rip==CALL_AT&&c->x86_64.rdi==CALL_ARG&&c->x86_64.rax==CALL_NR;
#elif defined(HAVE_cpu_context_riscv)
	return c->riscv.pc==CALL_AT&&c->riscv.gregs[10]==CALL_ARG&&c->riscv.gregs[17]==CALL_NR;
#else
	return false;
#endif
}

// the call is over with that result
static bool context_past_call(const cpu_context*c,unsigned length,intn_t result){
#if defined(HAVE_cpu_context_aarch64)
	return c->arm64.elr==CALL_AT+length&&c->arm64.x0==(uintn_t)result;
#elif defined(HAVE_cpu_context_arm)
	return c->arm.pc==CALL_AT+length&&c->arm.r0==(uintn_t)result;
#elif defined(HAVE_cpu_context_x86_64)
	return c->x86_64.rip==CALL_AT+length&&c->x86_64.rax==(uintn_t)result;
#elif defined(HAVE_cpu_context_riscv)
	return c->riscv.pc==CALL_AT+length&&c->riscv.gregs[10]==(uintn_t)result;
#else
	return false;
#endif
}

// a call that is interrupted, up to where what the signal does is known
static void call_interrupted(task*t,cpu_context*c,unsigned length,syscall_restart kind,intn_t result){
	context_call(c,length,0);
	syscall_restart_clear(t);
	syscall_restart_begin(t,c);
	if(kind==SYSCALL_RESTART_DEADLINE)(void)syscall_restart_mark_deadline(DEADLINE);
	else (void)syscall_restart_mark(kind);
	context_return(c,result);
	syscall_restart_end(t,c);
}

// whether a call with that last argument takes up the wait
static bool call_resumes(task*t,unsigned length,uintn_t last){
	uint64_t deadline=0;
	context_call(&next,length,last);
	syscall_restart_clear(t);
	syscall_restart_begin(t,&next);
	return syscall_restart_resume(&deadline)&&deadline==DEADLINE;
}

static void restart_deadline(task*t,unsigned length){
	uint64_t deadline;
	call_interrupted(t,&context,length,SYSCALL_RESTART_DEADLINE,-EINTR);
	syscall_restart_finish(t,&context);
	check(context_at_call(&context),"a timed call without a handler is made again");
	check(call_resumes(t,length,0),"the same call takes up the wait");
	check(!syscall_restart_resume(&deadline),"it does so once");
	check(!call_resumes(t,length,0),"another one like it does not");

	call_interrupted(t,&context,length,SYSCALL_RESTART_DEADLINE,-EINTR);
	syscall_restart_finish(t,&context);
	syscall_restart_handler(t,&context,SA_RESTART);
	check(context_past_call(&context,length,-EINTR),"a handler that comes before the call is made again has it fail with EINTR");
	syscall_restart_finish(t,&context);
	check(context_past_call(&context,length,-EINTR),"and it stays failed");
	check(!call_resumes(t,length,0),"and leaves no wait");

	call_interrupted(t,&context,length,SYSCALL_RESTART_DEADLINE,-EINTR);
	syscall_restart_finish(t,&context);
	check(!call_resumes(t,length,1),"a call that differs in its last argument takes up no wait");
	check(!call_resumes(t,length,0),"nor does one after that");

	call_interrupted(t,&context,length,SYSCALL_RESTART_DEADLINE,-EINTR);
	syscall_restart_finish(t,&context);
	syscall_restart_clear(t);
	check(!call_resumes(t,length,0),"a call that was not let in uses up the wait");

	call_interrupted(t,&context,length,SYSCALL_RESTART_DEADLINE,-EINTR);
	syscall_restart_handler(t,&context,SA_RESTART);
	check(context_past_call(&context,length,-EINTR),"a timed call fails with EINTR after a handler with SA_RESTART");
}

static void restart_kinds(task*t,unsigned length){
	static const struct{
		syscall_restart kind;
		uint64_t flags;
		bool again;
		const char*what;
	}cases[]={
		{SYSCALL_RESTART_SYS,SA_RESTART,true,"SYS with SA_RESTART"},
		{SYSCALL_RESTART_SYS,0,false,"SYS without SA_RESTART"},
		{SYSCALL_RESTART_NOINTR,0,true,"NOINTR without SA_RESTART"},
		{SYSCALL_RESTART_NOHAND,SA_RESTART,false,"NOHAND with SA_RESTART"},
	};
	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		call_interrupted(t,&context,length,cases[i].kind,-EINTR);
		syscall_restart_handler(t,&context,cases[i].flags);
		check(cases[i].again?context_at_call(&context):context_past_call(&context,length,-EINTR),cases[i].what);
		call_interrupted(t,&context,length,cases[i].kind,-EINTR);
		syscall_restart_finish(t,&context);
		syscall_restart_handler(t,&context,0);
		check(context_at_call(&context),"a call made again is so whatever comes before it");
	}
	call_interrupted(t,&context,length,SYSCALL_RESTART_SYS,3);
	syscall_restart_finish(t,&context);
	check(context_past_call(&context,length,3),"a call that did something is over");
	call_interrupted(t,&context,length,SYSCALL_RESTART_SYS,-EINTR);
	context_return(&context,5);
	syscall_restart_finish(t,&context);
	check(context_past_call(&context,length,5),"a result a debugger changed is kept");
}

static int syscall_restart_selftest(void){
	task*t=task_current();
	task_restart saved=t->restart;
	failed=0;
	restart_deadline(t,CALL_LENGTH);
	restart_kinds(t,CALL_LENGTH);
#if defined(HAVE_cpu_context_arm)
	// svc of Thumb
	restart_deadline(t,2);
	restart_kinds(t,2);
#endif
	t->restart=saved;
	log_info("syscall restart self test: %u failed",failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(syscall_restart,"syscall-restart","registers of interrupted system calls",syscall_restart_selftest,SELFTEST_DEFAULT);
