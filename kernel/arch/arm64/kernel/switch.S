/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 cooperative task context switch
 *
 */

#include<defines.h>
#include<kernel/asm.h>
#include<context.h>

.section .text,"ax"

/*
 * void arch_task_switch(cpu_context*from,cpu_context*to)
 *
 * Saves the state the AAPCS64 requires a callee to preserve into *from,
 * restores it from *to and returns into the restored lr. Caller saved
 * registers are deliberately not touched: the compiler already assumes they
 * are clobbered across this call, so saving them would be wasted work.
 *
 * On the very first switch into a task, arch_task_init_kernel() has seeded
 * lr with task_entry_trampoline and sp with the top of its stack, so the
 * ret below lands in the trampoline on the new stack.
 */
DECL_ASM_FUNC(arch_task_switch)
	// callee saved general purpose registers, frame pointer and return address
	stp x19, x20, [x0, #CTX_OFF_X(19)]
	stp x21, x22, [x0, #CTX_OFF_X(21)]
	stp x23, x24, [x0, #CTX_OFF_X(23)]
	stp x25, x26, [x0, #CTX_OFF_X(25)]
	stp x27, x28, [x0, #CTX_OFF_X(27)]
	stp x29, x30, [x0, #CTX_OFF_X(29)]
	mov x9, sp
	str x9, [x0, #CTX_OFF_SP]

	/*
	 * The interrupt mask travels with the task, because it is part of what
	 * this task was doing. A task switched away from inside an exception
	 * had interrupts masked by the hardware and must resume that way; the
	 * idle task, whose context starts zeroed, resumes with them enabled.
	 * Without this the mask would simply be whatever the previous occupant
	 * of the cpu left behind, and an idle loop that inherited a masked
	 * state would never see another timer interrupt.
	 */
	mrs x9, daif
	str x9, [x0, #CTX_OFF_DAIF]

	// callee saved vector registers, saved in full rather than just d8-d15
	stp q8,  q9,  [x0, #CTX_OFF_Q(8)]
	stp q10, q11, [x0, #CTX_OFF_Q(10)]
	stp q12, q13, [x0, #CTX_OFF_Q(12)]
	stp q14, q15, [x0, #CTX_OFF_Q(14)]

	// from here on we are running with the incoming task state
	ldp q8,  q9,  [x1, #CTX_OFF_Q(8)]
	ldp q10, q11, [x1, #CTX_OFF_Q(10)]
	ldp q12, q13, [x1, #CTX_OFF_Q(12)]
	ldp q14, q15, [x1, #CTX_OFF_Q(14)]

	ldr x9, [x1, #CTX_OFF_SP]
	mov sp, x9
	ldr x9, [x1, #CTX_OFF_DAIF]
	msr daif, x9
	ldp x19, x20, [x1, #CTX_OFF_X(19)]
	ldp x21, x22, [x1, #CTX_OFF_X(21)]
	ldp x23, x24, [x1, #CTX_OFF_X(23)]
	ldp x25, x26, [x1, #CTX_OFF_X(25)]
	ldp x27, x28, [x1, #CTX_OFF_X(27)]
	ldp x29, x30, [x1, #CTX_OFF_X(29)]
	ret
END_ASM_FUNC(arch_task_switch)
