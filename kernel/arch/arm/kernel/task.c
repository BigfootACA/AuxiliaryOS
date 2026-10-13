/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM32 task context setup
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
#include<platform.h>

static_assert(offsetof(cpu_context,arm)==CTX_OFF_ARM,"cpu_context.arm offset mismatch");
static_assert(offsetof(cpu_context,arm.r4)==CTX_OFF_R(4),"cpu_context.arm.r4 offset mismatch");
static_assert(offsetof(cpu_context,arm.sp)==CTX_OFF_SP,"cpu_context.arm.sp offset mismatch");
static_assert(offsetof(cpu_context,arm.lr)==CTX_OFF_LR,"cpu_context.arm.lr offset mismatch");
static_assert(offsetof(cpu_context,arm.pc)==CTX_OFF_PC,"cpu_context.arm.pc offset mismatch");
static_assert(offsetof(cpu_context,arm.cpsr)==CTX_OFF_CPSR,"cpu_context.arm.cpsr offset mismatch");

void arch_task_init_context(cpu_context*ctx){
	if(unlikely(!ctx))return;
	memset(ctx,0,sizeof(cpu_context));
	ctx->arch=ARCH_ARM;
	ctx->size=sizeof(cpu_context_arm);
	ctx->arm.cpsr=ARM_CPSR_MODE_SVC;
}

uintn_t arch_task_irq_flags(const cpu_context*ctx){
	uintn_t current=arm_read_daif();
	uintn_t saved=ctx?ctx->arm.cpsr:0;
	return (current&~ARM_CPSR_AIF_MASK)|(saved&ARM_CPSR_AIF_MASK);
}

uintn_t arch_task_context_sp(const cpu_context*ctx){
	return ctx?(uintn_t)ctx->arm.sp:0;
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
	/* AAPCS32 requires the stack to be eight-byte aligned at an interface. */
	top=(uintn_t)task->stack+task->stack_len;
	task->ctx.arm.sp=round_down(top,8);
	task->ctx.arm.lr=(uint32_t)(uintptr_t)task_entry_trampoline;
	task->ctx.arm.fp=0;
	return 0;
}
