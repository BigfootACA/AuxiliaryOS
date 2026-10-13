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
#include<platform.h>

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
