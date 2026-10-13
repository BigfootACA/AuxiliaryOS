/*
 * Copyright (c) 2015, Linaro Limited
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * from linux kernel source tree arch/arm64/kernel/smccc-call.S
 *
 */

#include<asm.h>
#include<smccc.h>
#include<kernel/core/asm.h>

.macro SMCCC instr
	push2(x29,x30)
	mov x29, sp
	nop
	\instr #0
	nop
	ldr x4, [sp, #16]
	stp x0, x1, [x4, #0x00]
	stp x2, x3, [x4, #0x10]
	ldr x4, [sp, #24]
	cbz x4, 1f
	ldr x9, [x4, #0]
	cmp x9, #ARM_SMCCC_QUIRK_QCOM_A6
	b.ne 1f
	str x6, [x4, 8]
1:	nop
	pop2(x29,x30)
	ret
.endm

DECL_ASM_FUNC(__arm_smccc_smc)
	SMCCC	smc
END_ASM_FUNC(__arm_smccc_smc)

DECL_ASM_FUNC(__arm_smccc_hvc)
	SMCCC	hvc
END_ASM_FUNC(__arm_smccc_hvc)

.macro SMCCC_1_2 instr
	stp x1, x19, [sp, #-16]!
	mov x19, x0
	ldp x0,  x1,  [x19, #0x00]
	ldp x2,  x3,  [x19, #0x10]
	ldp x4,  x5,  [x19, #0x20]
	ldp x6,  x7,  [x19, #0x30]
	ldp x8,  x9,  [x19, #0x40]
	ldp x10, x11, [x19, #0x50]
	ldp x12, x13, [x19, #0x60]
	ldp x14, x15, [x19, #0x70]
	ldp x16, x17, [x19, #0x80]
	\instr #0
	ldr x19, [sp]
	stp x0,  x1,  [x19, #0x00]
	stp x2,  x3,  [x19, #0x10]
	stp x4,  x5,  [x19, #0x20]
	stp x6,  x7,  [x19, #0x30]
	stp x8,  x9,  [x19, #0x40]
	stp x10, x11, [x19, #0x50]
	stp x12, x13, [x19, #0x60]
	stp x14, x15, [x19, #0x70]
	stp x16, x17, [x19, #0x80]
	ldp xzr, x19, [sp], #16
	ret
.endm

DECL_ASM_FUNC(arm_smccc_1_2_hvc)
	SMCCC_1_2 hvc
END_ASM_FUNC(arm_smccc_1_2_hvc)

DECL_ASM_FUNC(arm_smccc_1_2_smc)
	SMCCC_1_2 smc
END_ASM_FUNC(arm_smccc_1_2_smc)
