/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 EL1 registers read/write
 *
 */

#include<asm.h>
#include<kernel/asm.h>
#include<kernel/kernel.h>

DECL_ASM_FUNC(arm_enable_vfp_el1)
	push1(x0)
	mrs x0, cpacr_el1
	orr x0, x0, #CPACR_VFP_BITS
	msr cpacr_el1, x0
	isb
	pop1(x0)
	ret
END_ASM_FUNC(arm_enable_vfp_el1)

DECL_ASM_FUNC(arm_inv_tlb_el1)
	tlbi vmalle1
	dsb sy
	isb
	ret
END_ASM_FUNC(arm_inv_tlb_el1)

DECL_ASM_FUNC(arm_elx_to_el1)
	push4(x0,x1,x29,x30)
	CHECK_EL(x0)
3:	bl arm_el3_to_el2
2:	bl arm_el2_to_el1
1:	nop
	pop4(x0,x1,x29,x30)
	ret
END_ASM_FUNC(arm_elx_to_el1)

RW_SYSREG(vbar_el1,vbar_el1)
RW_SYSREG(actlr_el1,actlr_el1)
