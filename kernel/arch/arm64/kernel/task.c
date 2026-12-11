/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 task context setup
 *
 */

#define TAG "task"
#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<context.h>
#include<kernel/core/kernel.h>
#include<kernel/task/context.h>
#include<kernel/task/task.h>
#include<kernel/core/feature.h>
#include<platform.h>
#include<reference/cpacr.h>
#include<asm/hwcap.h>
#include<reference/esr.h>

extern void arch_sve_save(void*state);
extern void arch_sve_restore(const void*state);

static bool sve_available(void){
	return (arm_hwcap()&HWCAP_SVE)!=0;
}

static void sve_trap_el0(bool enabled){
	cpacr_data data=arm_read_cpacr_el1();
	data.ZEN=enabled?CPACR_4BIT_NO_TRAPPED:CPACR_4BIT_TRAP_EL0;
	arm_write_cpacr_el1(data);
}

static void sve_vector_length(void){
	uint64_t length=0;
	asm volatile(".arch_extension sve\n\tmsr zcr_el1, %0\n\tisb"::"r"(length));
}

void arch_task_init_context(cpu_context*ctx){
	if(unlikely(!ctx))return;
	memset(ctx,0,sizeof(cpu_context));
	ctx->arch=ARCH_ARM64;
	ctx->size=sizeof(cpu_context_aarch64);
}

uintn_t arch_task_irq_flags(const cpu_context*ctx){
	return ctx?ctx->arm64.daif:0;
}

uintn_t arch_task_context_sp(const cpu_context*ctx){
	return ctx?(uintn_t)ctx->arm64.sp:0;
}

void arch_task_user_vector_enter(const task*t){
	if(!sve_available())return;
	sve_trap_el0(false);
	sve_vector_length();
	if(t&&t->scope==TASK_USER&&t->sve_active){
		sve_trap_el0(true);
		arch_sve_restore(t->sve_p);
	}else sve_trap_el0(false);
}

void arch_task_user_vector_exit(task*t){
	if(t&&t->scope==TASK_USER&&t->sve_active&&sve_available())
		arch_sve_save(t->sve_p);
}

void arch_task_user_vector_return(void){
	task*current=task_current();
	if(current)current->kernel_mode=false;
	arch_task_user_vector_enter(task_current());
}

bool arch_task_sve_trap(task*t,cpu_context*ctx){
	if(!t||!ctx||ctx->arch!=ARCH_ARM64||t->scope!=TASK_USER||
		(ctx->arm64.esr>>26)!=ESR_EC_TRAP_SVE_ZEN||!sve_available())return false;
	if(!t->sve_active){
		memzero(t->sve_p,sizeof(t->sve_p));
		memzero(t->sve_ffr,sizeof(t->sve_ffr));
		t->sve_active=true;
	}
	return true;
}

void arch_task_sve_disable(task*t){
	if(!t)return;
	t->sve_active=false;
	memzero(t->sve_p,sizeof(t->sve_p));
	memzero(t->sve_ffr,sizeof(t->sve_ffr));
}

bool arch_task_sve_active(const task*t){
	return t&&t->sve_active&&sve_available();
}

void arch_task_sve_copy_out(const task*t,void*predicates,void*ffr){
	if(t&&predicates)memcpy(predicates,t->sve_p,sizeof(t->sve_p));
	if(t&&ffr)memcpy(ffr,t->sve_ffr,sizeof(t->sve_ffr));
}

void arch_task_sve_copy_in(task*t,const void*predicates,const void*ffr){
	if(!t||!predicates||!ffr)return;
	memcpy(t->sve_p,predicates,sizeof(t->sve_p));
	memcpy(t->sve_ffr,ffr,sizeof(t->sve_ffr));
	t->sve_active=true;
}

void arch_task_switch_user_tls(const task*t){
	arm_write_tpidr(t&&t->scope==TASK_USER?t->user_tls:0);
}

int arch_task_init_kernel(task*task,char*name,runnable_t*entry,void*arg){
	uintn_t top;
	(void)name;
	(void)entry;
	(void)arg;
	if(unlikely(!task||!task->stack))RET(EINVAL);
	if(unlikely(task->stack_len<PAGE_SIZE))RET(EINVAL);
	arch_task_init_context(&task->ctx);
	/*
	 * Stacks grow down and the AAPCS64 requires sp to stay 16 byte
	 * aligned. stack_len is a multiple of PAGE_SIZE so the top already
	 * is, but round anyway to keep this independent of that check.
	 */
	top=(uintn_t)task->stack+task->stack_len;
	task->ctx.arm64.sp=round_down(top,16);
	/*
	 * arch_task_switch() restores lr and returns into it, so the first
	 * instruction a new task executes is the trampoline. The entry point
	 * and its argument are read back from the task itself there, which
	 * avoids having to smuggle them through registers.
	 */
	task->ctx.arm64.lr=(uint64_t)(uintptr_t)task_entry_trampoline;
	task->ctx.arm64.fp=0;
	return 0;
}
