/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 EL2 registers read/write
 *
 */

#include<asm.h>
#include<kernel/asm.h>
#include<kernel/kernel.h>

DECL_ASM_FUNC(arm_enable_vfp_el2)
	push2(x0,x1)
	mrs x0, cpacr_el1
	orr x0, x0, #CPACR_VFP_BITS
	msr cpacr_el1, x0
	mov x1, #AARCH64_CPTR_TFP
	mrs x0, cptr_el2
	bic x0, x0, x1
	msr cptr_el2, x0
	pop2(x0,x1)
	ret
END_ASM_FUNC(arm_enable_vfp_el2)

DECL_ASM_FUNC(arm_inv_tlb_el2)
	tlbi alle2
	dsb sy
	isb
	ret
END_ASM_FUNC(arm_inv_tlb_el2)

DECL_ASM_FUNC(arm_el2_to_el1)
	push2(x0,x1)
	mov x1, sp
	mrs x0, CurrentEL
	cmp x0, #AARCH64_EL2
	bne 1f
	msr sctlr_el1, xzr
	mrs x0, hcr_el2
	orr x0, x0, #(1<<31)
	msr hcr_el2, x0
	mov x0, #0b0101
	msr spsr_el2, x0
	adr x0, 1f
	msr elr_el2, x0
	eret
1:	nop
	mov sp, x1
	pop2(x0,x1)
	ret
END_ASM_FUNC(arm_el2_to_el1)

DECL_ASM_FUNC(arm_elx_to_el2)
	push4(x0,x1,x29,x30)
	CHECK_EL(x0)
3:	bl arm_el3_to_el2
2:	nop
1:	nop
	pop4(x0,x1,x29,x30)
	ret
END_ASM_FUNC(arm_elx_to_el2)

RW_SYSREG(vbar_el2,vbar_el2)
RW_SYSREG(actlr_el2,actlr_el2)
