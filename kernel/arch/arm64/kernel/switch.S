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
#include<kernel/core/asm.h>
#include<kernel/soc/cpu.h>
#include<context.h>

.section .text,"ax"

/*
 * void arch_task_switch(
 *     cpu_context*from,cpu_context*to,uintn_t irq_flags,void*cookie
 * )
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
	 * The scheduler keeps IRQs masked between publishing the incoming task and
	 * this call. x2 is the state captured before taking sched_lock; save it
	 * instead of the temporarily masked DAIF.
	 */
	str x2, [x0, #CTX_OFF_DAIF]

	// callee saved vector registers, saved in full rather than just d8-d15
	stp q8,  q9,  [x0, #CTX_OFF_Q(8)]
	stp q10, q11, [x0, #CTX_OFF_Q(10)]
	stp q12, q13, [x0, #CTX_OFF_Q(12)]
	stp q14, q15, [x0, #CTX_OFF_Q(14)]
	mrs x9, fpsr
	str w9, [x0, #CTX_OFF_FPSR]
	mrs x9, fpcr
	str w9, [x0, #CTX_OFF_FPCR]

	/*
	 * Publish the switch as soon as the incoming stack is active. Keeping
	 * completion in assembly makes it impossible for a damaged or stale saved
	 * lr to resume C code without first releasing the outgoing task.
	 *
	 * Preserve the incoming context pointer and return address across the C
	 * call. The temporary pair also keeps the AAPCS64 stack alignment.
	 */
	ldr x9, [x1, #CTX_OFF_SP]
	// no limit is right for both stacks: an SError here is checked against none
	mrs x10, tpidr_el1
	cbz x10, 1f
	str xzr, [x10, #CPU_OFF_STACK_LIMIT]
1:	mov sp, x9
	// and the C code below against that of the new one
	cbz x10, 2f
	ldr x9, [x10, #CPU_OFF_STACK_NEXT_LIMIT]
	str x9, [x10, #CPU_OFF_STACK_LIMIT]
2:	ldr x9, [x1, #CTX_OFF_X(30)]
	stp x1, x9, [sp, #-16]!
	mov x0, x3
	bl sched_post_switch
	ldp x1, x9, [sp], #16

	// from here on restore the incoming task's callee-saved state
	ldp q8,  q9,  [x1, #CTX_OFF_Q(8)]
	ldp q10, q11, [x1, #CTX_OFF_Q(10)]
	ldp q12, q13, [x1, #CTX_OFF_Q(12)]
	ldp q14, q15, [x1, #CTX_OFF_Q(14)]
	ldr w10, [x1, #CTX_OFF_FPSR]
	msr fpsr, x10
	ldr w10, [x1, #CTX_OFF_FPCR]
	msr fpcr, x10
	ldp x19, x20, [x1, #CTX_OFF_X(19)]
	ldp x21, x22, [x1, #CTX_OFF_X(21)]
	ldp x23, x24, [x1, #CTX_OFF_X(23)]
	ldp x25, x26, [x1, #CTX_OFF_X(25)]
	ldp x27, x28, [x1, #CTX_OFF_X(27)]
	ldr x29, [x1, #CTX_OFF_X(29)]
	mov x30, x9
	ret
END_ASM_FUNC(arch_task_switch)
