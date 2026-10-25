/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 entry into EL0
 *
 */

#include<defines.h>
#include<limits.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>
#include<context.h>

.section .text,"ax"

/*
	 * noreturn void arch_enter_user(uintn_t entry, uintn_t stack)
 *
 * Drop to EL0 at `entry` with SP_EL0 set to `stack`.
 *
 * SP_EL1 is deliberately left exactly where it is. When the process traps
 * back in for a syscall or a fault, the vector builds its context below the
 * current SP_EL1, which is this task's own kernel stack; that is what makes
 * the exception land somewhere safe without a per task stack switch in the
 * vector itself. This function never returns, so nothing below this frame is
 * ever needed again.
 */
DECL_ASM_FUNC(arch_enter_user)
	/*
	 * Mask interrupts for the whole of this function.
	 *
	 * ELR_EL1 and SPSR_EL1 are architectural state, not registers we own:
	 * an exception taken between writing them and the eret overwrites both
	 * with its own return address and pstate. The handler restores what it
	 * saved, which is the interrupt's values, and the eret below would then
	 * "return" to wherever the interrupt happened to land, at EL1, with
	 * every general register already loaded from the user context.
	 *
	 * The eret restores PSTATE from SPSR_EL1, so the DAIF this sets is
	 * discarded at the moment of the return and user mode still gets the
	 * unmasked pstate below.
	 */
	msr daifset, #0xf
	stp x0, x1, [sp, #-16]!
	bl arch_task_user_vector_return
	ldp x0, x1, [sp], #16
	msr elr_el1, x0
	msr sp_el0, x1

	/*
	 * SPSR: M[3:0]=0b0000 selects EL0t and DAIF are all clear, so user mode
	 * runs with interrupts enabled. That is what lets the timer preempt a
	 * process that never makes a syscall, and Linux requires DAIF to be
	 * clear in a user pstate for exactly the same reason.
	 */
	mov x2, #0x0
	msr spsr_el1, x2

	/*
	 * Nothing from the kernel may leak into user registers. The one deliberate
	 * value is x0=SP, which lets the small static CRT parse argc/argv/envp.
	 */
	mov x2,  #0
	mov x3,  #0
	mov x4,  #0
	mov x5,  #0
	mov x6,  #0
	mov x7,  #0
	mov x8,  #0
	mov x9,  #0
	mov x10, #0
	mov x11, #0
	mov x12, #0
	mov x13, #0
	mov x14, #0
	mov x15, #0
	mov x16, #0
	mov x17, #0
	mov x18, #0
	mov x19, #0
	mov x20, #0
	mov x21, #0
	mov x22, #0
	mov x23, #0
	mov x24, #0
	mov x25, #0
	mov x26, #0
	mov x27, #0
	mov x28, #0
	mov x29, #0
	mov x30, #0
	movi v0.16b,  #0
	movi v1.16b,  #0
	movi v2.16b,  #0
	movi v3.16b,  #0
	movi v4.16b,  #0
	movi v5.16b,  #0
	movi v6.16b,  #0
	movi v7.16b,  #0
	movi v8.16b,  #0
	movi v9.16b,  #0
	movi v10.16b, #0
	movi v11.16b, #0
	movi v12.16b, #0
	movi v13.16b, #0
	movi v14.16b, #0
	movi v15.16b, #0
	movi v16.16b, #0
	movi v17.16b, #0
	movi v18.16b, #0
	movi v19.16b, #0
	movi v20.16b, #0
	movi v21.16b, #0
	movi v22.16b, #0
	movi v23.16b, #0
	movi v24.16b, #0
	movi v25.16b, #0
	movi v26.16b, #0
	movi v27.16b, #0
	movi v28.16b, #0
	movi v29.16b, #0
	movi v30.16b, #0
	movi v31.16b, #0
	msr fpsr, xzr
	msr fpcr, xzr
	mov x0,  x1
	mov x1,  #0
	dsb sy
	isb
	eret
END_ASM_FUNC(arch_enter_user)

/*
 * noreturn void arch_user_return(cpu_context*ctx)
 *
 * Return to EL0 with the exact register state held in ctx. This is the same
 * epilogue the exception vector runs, made callable so that a freshly forked
 * child can resume from its parent's trap frame rather than from a fresh
 * entry point.
 */
DECL_ASM_FUNC(arch_user_return)
	/*
	 * Mask interrupts, for the same reason as arch_enter_user above and
	 * with more urgency: this function writes ELR_EL1 and SPSR_EL1 in its
	 * first few instructions and then runs forty more restoring registers
	 * before it erets. Unlike the exception vector, which the hardware
	 * enters with DAIF already masked, this is called from ordinary task
	 * context with interrupts on.
	 *
	 * An interrupt in that window clobbered both registers. The handler
	 * put its own values back, and the eret at the end of this function
	 * then returned to the kernel address the interrupt was taken at,
	 * still at EL1, with every general register holding the user's values.
	 * The symptom was a fault a few instructions further down this very
	 * function with a user program counter in LR and a user stack pointer
	 * in FP.
	 */
	msr daifset, #0xf
	mov x27, x0
	bl arch_task_user_vector_return

	ldr x1, [x27, #CTX_OFF_ELR]
	msr elr_el1, x1
	ldr x1, [x27, #CTX_OFF_SPSR]
	msr spsr_el1, x1
	ldr x1, [x27, #CTX_OFF_SP]
	msr sp_el0, x1

	ldp q0,  q1,  [x27, #CTX_OFF_Q(0)]
	ldp q2,  q3,  [x27, #CTX_OFF_Q(2)]
	ldp q4,  q5,  [x27, #CTX_OFF_Q(4)]
	ldp q6,  q7,  [x27, #CTX_OFF_Q(6)]
	ldp q8,  q9,  [x27, #CTX_OFF_Q(8)]
	ldp q10, q11, [x27, #CTX_OFF_Q(10)]
	ldp q12, q13, [x27, #CTX_OFF_Q(12)]
	ldp q14, q15, [x27, #CTX_OFF_Q(14)]
	ldp q16, q17, [x27, #CTX_OFF_Q(16)]
	ldp q18, q19, [x27, #CTX_OFF_Q(18)]
	ldp q20, q21, [x27, #CTX_OFF_Q(20)]
	ldp q22, q23, [x27, #CTX_OFF_Q(22)]
	ldp q24, q25, [x27, #CTX_OFF_Q(24)]
	ldp q26, q27, [x27, #CTX_OFF_Q(26)]
	ldp q28, q29, [x27, #CTX_OFF_Q(28)]
	ldp q30, q31, [x27, #CTX_OFF_Q(30)]
	ldr w1, [x27, #CTX_OFF_FPSR]
	msr fpsr, x1
	ldr w1, [x27, #CTX_OFF_FPCR]
	msr fpcr, x1

	ldp x2,  x3,  [x27, #CTX_OFF_X(2)]
	ldp x4,  x5,  [x27, #CTX_OFF_X(4)]
	ldp x6,  x7,  [x27, #CTX_OFF_X(6)]
	ldp x8,  x9,  [x27, #CTX_OFF_X(8)]
	ldp x10, x11, [x27, #CTX_OFF_X(10)]
	ldp x12, x13, [x27, #CTX_OFF_X(12)]
	ldp x14, x15, [x27, #CTX_OFF_X(14)]
	ldp x16, x17, [x27, #CTX_OFF_X(16)]
	ldp x18, x19, [x27, #CTX_OFF_X(18)]
	ldp x20, x21, [x27, #CTX_OFF_X(20)]
	ldp x22, x23, [x27, #CTX_OFF_X(22)]
	ldp x24, x25, [x27, #CTX_OFF_X(24)]
	ldp x28, x29, [x27, #CTX_OFF_X(28)]
	ldr x30,      [x27, #CTX_OFF_X(30)]
	ldp x0,  x1,  [x27, #CTX_OFF_X(0)]
	// x27 is the base pointer, so it has to be the last thing restored
	ldp x26, x27, [x27, #CTX_OFF_X(26)]
	dsb sy
	isb
	eret
END_ASM_FUNC(arch_user_return)
