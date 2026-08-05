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
#include<kernel/asm.h>
#include<context.h>

.section .text,"ax"

/*
 * void arch_task_switch(cpu_context*from,cpu_context*to,uintn_t irq_flags)
 *
 * The soft-float AAPCS makes r4-r11, sp and lr callee saved. The compiler is
 * already prepared for r0-r3 and r12 to be clobbered by this call. VFP state
 * is not part of the selected ABI and therefore cannot be live here.
 */
DECL_ASM_FUNC(arch_task_switch)
	mov r3, r2
	add r2, r0, #CTX_OFF_R(4)
	stmia r2, {r4-r11}
	str sp, [r0, #CTX_OFF_SP]
	str lr, [r0, #CTX_OFF_LR]
	str r3, [r0, #CTX_OFF_CPSR]

	add r2, r1, #CTX_OFF_R(4)
	ldmia r2, {r4-r11}
	ldr sp, [r1, #CTX_OFF_SP]
	ldr lr, [r1, #CTX_OFF_LR]

	bx lr
END_ASM_FUNC(arch_task_switch)
