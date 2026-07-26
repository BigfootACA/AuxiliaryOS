/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 EL3 registers read/write
 *
 */

#include<asm.h>
#include<kernel/asm.h>
#include<kernel/kernel.h>

DECL_ASM_FUNC(arm_enable_vfp_el3)
	push2(x0,x1)
	mrs x0, cpacr_el1
	orr x0, x0, #CPACR_VFP_BITS
	msr cpacr_el1, x0
	mov x1, #AARCH64_CPTR_TFP
	mrs x0, cptr_el3
	bic x0, x0, x1
	msr cptr_el3, x0
	mrs x0, cptr_el2
	bic x0, x0, x1
	msr cptr_el2, x0
	pop2(x0,x1)
	ret
END_ASM_FUNC(arm_enable_vfp_el3)

DECL_ASM_FUNC(arm_inv_tlb_el3)
	tlbi alle3
	dsb sy
	isb
	ret
END_ASM_FUNC(arm_inv_tlb_el3)

DECL_ASM_FUNC(arm_el3_to_el2)
	push2(x0,x1)
	mov x1, sp
	mrs x0, CurrentEL
	cmp x0, #AARCH64_EL3
	bne 1f
	msr sctlr_el2, xzr
	msr hcr_el2, xzr
	mrs x0, scr_el3
	orr x0, x0, #(1<<10)
	orr x0, x0, #(1<<0)
	msr scr_el3, x0
	mov x0, #0b01001
	msr spsr_el3, x0
	adr x0, 1f
	msr elr_el3, x0
	eret
1:	nop
	mov sp, x1
	pop2(x0,x1)
	ret
END_ASM_FUNC(arm_el3_to_el2)

RW_SYSREG(vbar_el3,vbar_el3)
RW_SYSREG(actlr_el3,actlr_el3)
