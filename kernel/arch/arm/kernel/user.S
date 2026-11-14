/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM32 entry and return to user mode
 *
 */

#include<defines.h>
#include<kernel/core/asm.h>
#include<context.h>

.fpu vfpv4

.section .text,"ax"

/* noreturn void arch_enter_user(uintn_t entry,uintn_t stack) */
DECL_ASM_FUNC(arch_enter_user)
	cpsid aif
	adr r2, .Linitial_vfp
	vldmia r2!, {d0-d15}
	vldmia r2!, {d16-d31}
	mov r2, #0
	vmsr fpscr, r2

	/* Load the user-mode banked sp/lr without abandoning the SVC stack. */
	sub sp, sp, #8
	str r1, [sp]
	mov r2, #0
	str r2, [sp, #4]
	mov r3, sp
	ldmia r3, {sp, lr}^
	nop
	add sp, sp, #8

	/* ARM user mode, with asynchronous exceptions enabled on return. */
	mov r2, #ARM_CPSR_MODE_USR
	msr spsr_cxsf, r2
	mov lr, r0

	/* r0 deliberately carries the initial stack pointer to the user CRT. */
	mov r0, r1
	mov r1, #0
	mov r2, #0
	mov r3, #0
	mov r4, #0
	mov r5, #0
	mov r6, #0
	mov r7, #0
	mov r8, #0
	mov r9, #0
	mov r10, #0
	mov r11, #0
	mov r12, #0
	dsb sy
	isb
	movs pc, lr
END_ASM_FUNC(arch_enter_user)

/* noreturn void arch_user_return(cpu_context*ctx) */
DECL_ASM_FUNC(arch_user_return)
	cpsid aif
	mov r12, r0
	add r1, r12, #CTX_OFF_VFP
	vldmia r1!, {d0-d15}
	vldmia r1!, {d16-d31}
	ldr r1, [r12, #CTX_OFF_FPSCR]
	vmsr fpscr, r1

	/* Restore the user banked registers while retaining the SVC stack. */
	add r1, r12, #CTX_OFF_SP
	ldmia r1, {sp, lr}^
	nop
	ldr r1, [r12, #CTX_OFF_CPSR]
	msr spsr_cxsf, r1
	ldr lr, [r12, #CTX_OFF_PC]

	/* lr_svc is the return PC, allowing every shared register to be exact. */
	add r12, r12, #CTX_OFF_R(0)
	dsb sy
	isb
	ldmia r12, {r0-r12}
	movs pc, lr
END_ASM_FUNC(arch_user_return)

.balign 8
.Linitial_vfp:
	.zero 256
