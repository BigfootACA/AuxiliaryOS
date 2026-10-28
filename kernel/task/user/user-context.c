/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"user-private.h"

void user_context_exec(cpu_context*ctx,uintn_t entry,uintn_t sp){
#if defined(HAVE_cpu_context_aarch64)
	memzero(&ctx->arm64,sizeof(ctx->arm64));
	ctx->arm64.elr=entry;
	ctx->arm64.sp=sp;
	ctx->arm64.spsr=0;
#elif defined(HAVE_cpu_context_arm)
	memzero(&ctx->arm,sizeof(ctx->arm));
	ctx->arm.pc=(uint32_t)entry;
	ctx->arm.sp=(uint32_t)sp;
	ctx->arm.cpsr=ARM_CPSR_MODE_USR;
#elif defined(HAVE_cpu_context_x86_64)
	arch_task_init_context(ctx);
	ctx->x86_64.rip=entry;
	ctx->x86_64.rsp=sp;
	ctx->x86_64.cs=0x23;
	ctx->x86_64.ss=0x1b;
#elif defined(HAVE_cpu_context_riscv)
	arch_task_init_context(ctx);
	ctx->riscv.pc=entry;
	ctx->riscv.sp=sp;
	ctx->riscv.sstatus=RISCV_SSTATUS_SPIE;
#endif
}

void user_context_set_fork_result(cpu_context*ctx){
#if defined(HAVE_cpu_context_aarch64)
	ctx->arm64.x0=0;
#elif defined(HAVE_cpu_context_arm)
	ctx->arm.r0=0;
#elif defined(HAVE_cpu_context_x86_64)
	ctx->x86_64.rax=0;
#elif defined(HAVE_cpu_context_riscv)
	/* ecall leaves sepc on the instruction; resume after it in the child. */
	ctx->riscv.pc+=4;
	ctx->riscv.gregs[10]=0;
#endif
}

void user_context_set_stack(cpu_context*ctx,uintn_t stack){
	if(!stack)return;
#if defined(HAVE_cpu_context_aarch64)
	ctx->arm64.sp=stack;
#elif defined(HAVE_cpu_context_arm)
	ctx->arm.sp=(uint32_t)stack;
#elif defined(HAVE_cpu_context_x86_64)
	ctx->x86_64.rsp=stack;
#elif defined(HAVE_cpu_context_riscv)
	ctx->riscv.sp=stack;
#endif
}

void user_context_validate(task*t,cpu_context*ctx){
#if defined(HAVE_cpu_context_riscv)
	(void)t;
	PANIC_IF(ctx->arch!=ARCH_RISCV32&&ctx->arch!=ARCH_RISCV64,
		"invalid riscv child context");
	PANIC_IF(ctx->riscv.pc<VIRT_USER_START||ctx->riscv.pc>=VIRT_USER_END||
		ctx->riscv.sp<VIRT_USER_START||ctx->riscv.sp>=VIRT_USER_END,
		"invalid riscv child user range");
#elif defined(HAVE_cpu_context_x86_64)
	(void)t;
	PANIC_IF(ctx->arch!=ARCH_X86_64||ctx->x86_64.cs!=0x23||ctx->x86_64.ss!=0x1b,
		"invalid x86 child context");
	if(ctx->x86_64.rip<VIRT_USER_START||ctx->x86_64.rip>=VIRT_USER_END||
		ctx->x86_64.rsp<VIRT_USER_START||ctx->x86_64.rsp>=VIRT_USER_END)
		task_exit_signal(SIGSEGV);
#elif defined(HAVE_cpu_context_aarch64)
	PANIC_IF(
		ctx->arch!=ARCH_ARM64,
		"forked child %"FMT_64" has a context for architecture %d",
		(int64_t)t->pid,(int)ctx->arch
	);
	PANIC_IF(
		(ctx->arm64.spsr&0xF)!=0,
		"forked child %"FMT_64" would return to mode 0x%"FMT_H64", not EL0t",
		(int64_t)t->pid,ctx->arm64.spsr&0xF
	);
	PANIC_IF(
		ctx->arm64.elr<VIRT_USER_START||ctx->arm64.elr>=VIRT_USER_END,
		"forked child %"FMT_64" would return to 0x%"FMT_H64", outside user space",
		(int64_t)t->pid,ctx->arm64.elr
	);
	PANIC_IF(
		ctx->arm64.sp<VIRT_USER_START||ctx->arm64.sp>=VIRT_USER_END,
		"forked child %"FMT_64" would return with sp 0x%"FMT_H64", outside user space",
		(int64_t)t->pid,ctx->arm64.sp
	);
#elif defined(HAVE_cpu_context_arm)
	PANIC_IF(
		ctx->arch!=ARCH_ARM,
		"forked child %"FMT_64" has a context for architecture %d",
		(int64_t)t->pid,(int)ctx->arch
	);
	PANIC_IF(
		(ctx->arm.cpsr&ARM_CPSR_MODE_MASK)!=ARM_CPSR_MODE_USR,
		"forked child %"FMT_64" would return to ARM mode 0x%"FMT_H32,
		(int64_t)t->pid,ctx->arm.cpsr&ARM_CPSR_MODE_MASK
	);
	PANIC_IF(
		ctx->arm.pc<VIRT_USER_START||ctx->arm.pc>=VIRT_USER_END,
		"forked child %"FMT_64" would return to 0x%"FMT_H32", outside user space",
		(int64_t)t->pid,ctx->arm.pc
	);
	PANIC_IF(
		ctx->arm.sp<VIRT_USER_START||ctx->arm.sp>=VIRT_USER_END,
		"forked child %"FMT_64" would return with sp 0x%"FMT_H32", outside user space",
		(int64_t)t->pid,ctx->arm.sp
	);
#endif
}
