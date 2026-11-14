/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARMv7 exception vectors
 *
 */

#include<defines.h>
#include<kernel/core/asm.h>
#include<context.h>
#include"exception.h"

.fpu vfpv4

.section .text.vectors,"ax"

/*
 * Save the architectural return state directly on the SVC stack. No IRQ,
 * abort or undefined-mode stack is needed, and all C code runs in SVC mode.
 * The shared registers are saved before the vector number uses r0.
 */
.macro arm_vector_entry vector, correction=0
	.if \correction
		sub lr, lr, #\correction
	.endif
	srsdb sp!, #ARM_MODE_SVC
	cpsid aif, #ARM_MODE_SVC
	stmdb sp!, {r0-r12}
	sub sp, sp, #ARM_EXC_ALIGN_PAD
	mov r0, #\vector
	b arm_exception_common
.endm

.balign 32
vector_table:
	.globl vector_table
	.type vector_table, %object
	b arm_vector_reset
	b arm_vector_undefined
	b arm_vector_svc
	b arm_vector_prefetch
	b arm_vector_data
	b arm_vector_reserved
	b arm_vector_irq
	b arm_vector_fiq
DECL_ASM_END(vector_table)

DECL_ASM_FUNC(arm_vector_reset)
	b cpu_freeze
END_ASM_FUNC(arm_vector_reset)

DECL_ASM_FUNC(arm_vector_undefined)
	/* The instruction width is recovered from SPSR after the frame exists. */
	arm_vector_entry ARM_EXC_UNDEFINED
END_ASM_FUNC(arm_vector_undefined)

DECL_ASM_FUNC(arm_vector_svc)
	/* LR already names the instruction after SVC. */
	arm_vector_entry ARM_EXC_SVC
END_ASM_FUNC(arm_vector_svc)

DECL_ASM_FUNC(arm_vector_prefetch)
	arm_vector_entry ARM_EXC_PREFETCH, 4
END_ASM_FUNC(arm_vector_prefetch)

DECL_ASM_FUNC(arm_vector_data)
	arm_vector_entry ARM_EXC_DATA, 8
END_ASM_FUNC(arm_vector_data)

DECL_ASM_FUNC(arm_vector_reserved)
	arm_vector_entry ARM_EXC_RESERVED
END_ASM_FUNC(arm_vector_reserved)

DECL_ASM_FUNC(arm_vector_irq)
	arm_vector_entry ARM_EXC_IRQ, 4
END_ASM_FUNC(arm_vector_irq)

DECL_ASM_FUNC(arm_vector_fiq)
	arm_vector_entry ARM_EXC_FIQ, 4
END_ASM_FUNC(arm_vector_fiq)

DECL_ASM_FUNC(arm_exception_common)
	/* Keep user VFP state on the exception stack across scheduling. */
	sub sp, sp, #ARM_EXC_FRAME_SIZE
	mov r5, r0
	add r0, sp, #CTX_OFF_VFP
	vstmia r0!, {d0-d15}
	vstmia r0!, {d16-d31}
	vmrs r1, fpscr
	str r1, [sp, #CTX_OFF_FPSCR]

	/* cpu_context.arch and cpu_context.size are uint64_t on ILP32 too. */
	mov r0, #ARM_EXC_ARCH
	mov r1, #0
	str r0, [sp, #0x00]
	str r1, [sp, #0x04]
	mov r0, #ARM_EXC_CONTEXT_SIZE
	str r0, [sp, #0x08]
	str r1, [sp, #0x0c]

	/* Copy the unmodified r0-r12 saved by the vector stub into the frame. */
	add r0, sp, #ARM_EXC_TEMP_REGS
	add r1, sp, #CTX_OFF_R(0)
	mov r2, #13
1:	ldr r3, [r0], #4
	str r3, [r1], #4
	subs r2, r2, #1
	bne 1b

	ldr r0, [sp, #ARM_EXC_SAVED_PC]
	ldr r1, [sp, #ARM_EXC_SAVED_CPSR]
	str r0, [sp, #CTX_OFF_PC]
	str r1, [sp, #CTX_OFF_CPSR]
	str r5, [sp, #CTX_OFF_VECTOR]

	/* Undefined LR names the following instruction; expose the faulting PC. */
	cmp r5, #ARM_EXC_UNDEFINED
	bne 2f
	tst r1, #ARM_CPSR_T
	moveq r2, #4
	movne r2, #2
	sub r0, r0, r2
	str r0, [sp, #CTX_OFF_PC]
2:
	/* Only aborts have meaningful fault address and status registers. */
	mov r0, #0
	mov r1, #0
	cmp r5, #ARM_EXC_DATA
	beq 3f
	cmp r5, #ARM_EXC_PREFETCH
	beq 4f
	b 5f
3:	mrc p15, 0, r0, c6, c0, 0  /* DFAR */
	mrc p15, 0, r1, c5, c0, 0  /* DFSR */
	b 5f
4:	mrc p15, 0, r0, c6, c0, 2  /* IFAR */
	mrc p15, 0, r1, c5, c0, 1  /* IFSR */
5:	str r0, [sp, #CTX_OFF_FAR]
	str r1, [sp, #CTX_OFF_FSR]

	/* Capture the stack and link registers banked by the interrupted mode. */
	ldr r0, [sp, #CTX_OFF_CPSR]
	and r0, r0, #ARM_CPSR_MODE_MASK
	cmp r0, #ARM_MODE_USR
	beq 6f
	cmp r0, #ARM_MODE_SYS
	beq 6f
	cmp r0, #ARM_MODE_SVC
	beq 7f
	/* Nested exception modes are deliberately rejected by the C handler. */
	mov r0, #0
	str r0, [sp, #CTX_OFF_SP]
	str r0, [sp, #CTX_OFF_LR]
	b 8f
6:	add r0, sp, #CTX_OFF_SP
	stmia r0, {sp, lr}^
	nop
	b 8f
7:	add r0, sp, #ARM_EXC_ORIGINAL_SVC_SP
	str r0, [sp, #CTX_OFF_SP]
	str lr, [sp, #CTX_OFF_LR]
8:
	mov r0, r5
	mov r1, sp
	bl arm_exception_handler

	/* C may have changed pc/cpsr, so update the pair RFE will consume. */
	ldr r0, [sp, #CTX_OFF_PC]
	str r0, [sp, #ARM_EXC_SAVED_PC]
	ldr r0, [sp, #CTX_OFF_CPSR]
	str r0, [sp, #ARM_EXC_SAVED_CPSR]
	and r0, r0, #ARM_CPSR_MODE_MASK
	cmp r0, #ARM_MODE_USR
	beq 9f
	cmp r0, #ARM_MODE_SYS
	beq 9f
	cmp r0, #ARM_MODE_SVC
	beq 10f
	b cpu_freeze
9:	add r0, sp, #CTX_OFF_SP
	ldmia r0, {sp, lr}^
	nop
	b 11f
10:	ldr lr, [sp, #CTX_OFF_LR]
11:
	add r0, sp, #CTX_OFF_VFP
	vldmia r0!, {d0-d15}
	vldmia r0!, {d16-d31}
	ldr r1, [sp, #CTX_OFF_FPSCR]
	vmsr fpscr, r1
	/* RFE writeback restores SP_svc to exactly where the exception found it. */
	add sp, sp, #CTX_OFF_R(0)
	ldmia sp!, {r0-r12}
	add sp, sp, #0x100
	add sp, sp, #(ARM_EXC_RFE_SKIP-0x100)
	rfeia sp!
END_ASM_FUNC(arm_exception_common)

/* Install the table for the address at which this code is currently running. */
DECL_ASM_FUNC(arm_install_vectors)
	mrc p15, 0, r1, c1, c0, 0
	bic r1, r1, #ARM_SCTLR_V
	bic r1, r1, #ARM_SCTLR_TE
	dsb sy
	mcr p15, 0, r1, c1, c0, 0
	isb
	adr r0, vector_table
	mcr p15, 0, r0, c12, c0, 0
	isb
	bx lr
END_ASM_FUNC(arm_install_vectors)
