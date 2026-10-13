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
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>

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
	isb
	pop2(x0,x1)
	ret
END_ASM_FUNC(arm_enable_vfp_el3)

DECL_ASM_FUNC(arm_inv_tlb_el3)
	dsb sy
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
	/* Linux INIT_SCTLR_EL2_MMU_OFF, including architectural RES1 bits. */
	movz x0, #0x0830
	movk x0, #0x30c5, lsl #16
	msr sctlr_el2, x0
	mov x0, #(1<<31)
	msr hcr_el2, x0
	/* Do not leave lower-EL FP, system-register or PMU accesses trapped to EL3. */
	msr cptr_el3, xzr
	msr mdcr_el3, xzr
	/*
	 * Do not inherit firmware traps such as SMD, TWI or TWE.  Keep only
	 * AArch64 lower ELs, HVC enable, the architectural RES1 bits and the
	 * non-secure state.  SMD deliberately remains clear so EL1 SCM calls work.
	 */
	mov x0, #0x531
	orr x0, x0, #(1<<16)             /* APK */
	orr x0, x0, #(1<<17)             /* API */
	mrs x2, id_aa64pfr1_el1
	ubfx x2, x2, #8, #4
	cbz x2, 2f
	orr x0, x0, #(1<<26)             /* ATA */
2:	mrs x2, id_aa64mmfr0_el1
	ubfx x2, x2, #56, #4
	cbz x2, 3f
	orr x0, x0, #(1<<27)             /* FGTEn */
	cmp x2, #2
	b.lt 3f
	orr x0, x0, #(1ULL<<59)          /* FGTEn2 */
3:	mrs x2, id_aa64mmfr0_el1
	ubfx x2, x2, #60, #4
	cbz x2, 4f
	orr x0, x0, #(1<<28)             /* ECVEn */
4:	mrs x2, id_aa64mmfr1_el1
	ubfx x2, x2, #40, #4
	cbz x2, 5f
	orr x0, x0, #(1ULL<<38)          /* HXEn */
5:	mrs x2, id_aa64pfr1_el1
	ubfx x2, x2, #24, #4
	cbz x2, 6f
	orr x0, x0, #(1ULL<<41)          /* EnTP2 */
6:
	msr scr_el3, x0
	msr sp_el2, x1
	/* EL2h with all asynchronous exceptions masked during setup. */
	mov x0, #0x3c9
	msr spsr_el3, x0
	adr x0, 1f
	msr elr_el3, x0
	isb
	eret
1:	nop
	mov sp, x1
	pop2(x0,x1)
	ret
END_ASM_FUNC(arm_el3_to_el2)

RW_SYSREG(vbar_el3,vbar_el3)
RW_SYSREG(actlr_el3,actlr_el3)
