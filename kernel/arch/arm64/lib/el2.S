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
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>
#include<arch/arm64/pan-asm.h>

DECL_ASM_FUNC(arm_enable_vfp_el2)
	push2(x0,x1)
	mrs x0, cpacr_el1
	orr x0, x0, #CPACR_VFP_BITS
	msr cpacr_el1, x0
	mov x1, #AARCH64_CPTR_TFP
	mrs x0, cptr_el2
	bic x0, x0, x1
	msr cptr_el2, x0
	isb
	pop2(x0,x1)
	ret
END_ASM_FUNC(arm_enable_vfp_el2)

DECL_ASM_FUNC(arm_inv_tlb_el2)
	dsb sy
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
	/* Linux INIT_SCTLR_EL1_MMU_OFF for a little-endian EL1 host. */
	movz x0, #0x0800
	movk x0, #0x3050, lsl #16
	mrs x1, hcr_el2
	tbnz x1, #34, 2f
	msr sctlr_el1, x0
	arm64_sctlr_pan_policy sctlr_el1,x2,x3
	b 3f
2:	arm64_sctlr_pan_policy S3_5_C1_C0_0,x2,x3
3:	orr x1, x1, #(1<<31)
	msr hcr_el2, x1
	mov x1, sp
	msr sp_el1, x1
	/* EL1h with debug, SError, IRQ and FIQ masked until VBAR_EL1 exists. */
	mov x0, #0x3c5
	cbz x2, 4f
	orr x0, x0, #AARCH64_PSTATE_PAN
4:
	msr spsr_el2, x0
	adr x0, 1f
	msr elr_el2, x0
	isb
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
