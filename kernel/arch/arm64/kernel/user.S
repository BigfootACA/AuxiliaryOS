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
#include<kernel/asm.h>
#include<kernel/kernel.h>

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
	msr elr_el1, x0
	msr sp_el0, x1

	/*
	 * SPSR: M[3:0]=0b0000 selects EL0t, and DAIF are all masked. There is
	 * no interrupt controller yet, so leaving them unmasked would only
	 * mean a stray interrupt in user mode hits the fatal path.
	 */
	mov x2, #0x3c0
	msr spsr_el1, x2

	/*
	 * Nothing from the kernel may leak into user registers. x0 and x1 are
	 * cleared last because they hold the arguments we just consumed.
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
	mov x0,  #0
	mov x1,  #0
	dsb sy
	isb
	eret
END_ASM_FUNC(arch_enter_user)
