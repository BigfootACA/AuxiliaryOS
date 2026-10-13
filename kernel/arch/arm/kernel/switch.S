/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM32 cooperative task context switch
 *
 */

#include<defines.h>
#include<kernel/core/asm.h>
#include<context.h>

.section .text,"ax"

/*
 * void arch_task_switch(
 *     cpu_context*from,cpu_context*to,uintn_t irq_flags,void*cookie
 * )
 *
 * The soft-float AAPCS makes r4-r11, sp and lr callee saved. The compiler is
 * already prepared for r0-r3 and r12 to be clobbered by this call. VFP state
 * is not part of the selected ABI and therefore cannot be live here.
 */
DECL_ASM_FUNC(arch_task_switch)
	mov r12, r3
	str r2, [r0, #CTX_OFF_CPSR]
	add r2, r0, #CTX_OFF_R(4)
	stmia r2, {r4-r11}
	str sp, [r0, #CTX_OFF_SP]
	str lr, [r0, #CTX_OFF_LR]

	/*
	 * Complete ownership transfer on the incoming stack before trusting its
	 * saved return address. Save the context pointer and lr as an aligned pair
	 * across the C call, then restore the callee-saved register set.
	 */
	ldr r2, [r1, #CTX_OFF_SP]
	ldr r3, [r1, #CTX_OFF_LR]
	mov sp, r2
	push {r1,r3}
	mov r0, r12
	bl sched_post_switch
	pop {r1,r3}
	add r2, r1, #CTX_OFF_R(4)
	ldmia r2, {r4-r11}
	mov lr, r3

	bx lr
END_ASM_FUNC(arch_task_switch)
