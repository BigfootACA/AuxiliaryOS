/*
 * Copyright (c) 2015, Linaro Limited
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * ARM32 SMCCC calls
 */

#include<kernel/core/asm.h>

.macro SMCCC_CALL instruction
	push {r4-r8, lr}
	add r8, sp, #24
	ldr r4, [r8, #0]
	ldr r5, [r8, #4]
	ldr r6, [r8, #8]
	ldr r7, [r8, #12]
	\instruction #0
	ldr r4, [r8, #16]
	cmp r4, #0
	stmne r4, {r0-r3}
	pop {r4-r8, pc}
.endm

DECL_ASM_FUNC(__arm_smccc_smc)
	SMCCC_CALL smc
END_ASM_FUNC(__arm_smccc_smc)

DECL_ASM_FUNC(__arm_smccc_hvc)
	SMCCC_CALL hvc
END_ASM_FUNC(__arm_smccc_hvc)
