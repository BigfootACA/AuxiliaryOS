/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARMv7-LPAE early virtual-memory transition
 */

#include<defines.h>
#include<asm.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>

.balign 0x1000
.section .mmu.data,"aw"
.balign 0x1000
/* Match the 64 table pages represented by mmu_tbl_usage. */
DECL_ASM_SPACE_SIZE(mmu_tbl,0x40000)
DECL_ASM_VAR64(mmu_tbl_usage,0)

.section .text,"ax"

/* Return at the high alias and report the physical-to-virtual offset in r0. */
DECL_ASM_FUNC(switch_to_virt)
	UNREL_ADDR(image_phy_start,r2,r3)
	ldr r2, [r2]
	movw r1, #:lower16:VIRT_KERNEL_START
	movt r1, #:upper16:VIRT_KERNEL_START
	sub r0, r1, r2
	add lr, lr, r0
	bx lr
END_ASM_FUNC(switch_to_virt)

DECL_ASM_FUNC(primary_setup_mmu)
	/* Six saved registers keep the AAPCS stack alignment at eight bytes. */
	push {r4-r8,lr}
	bl mmu_early_init_table
	cmp r0, #0
	bne .Lprimary_mmu_failed

	/* switch_to_virt fixes this call's LR; the stack is fixed immediately. */
	bl switch_to_virt
	add sp, sp, r0
	ldr r1, [sp, #20]
	add r1, r1, r0
	str r1, [sp, #20]

	/* Rebase dynamic pointers from the physical image to its high alias. */
	UNREL_ADDR(image_phy_start,r0,r4)
	ldr r0, [r0]
	movw r1, #:lower16:VIRT_KERNEL_START
	movt r1, #:upper16:VIRT_KERNEL_START
	UNREL_ADDR(image_virt_start,r2,r4)
	str r1, [r2]
	bl do_relocations

	/* Nothing may execute through the temporary identity map after this. */
	bl mmu_early_init_post_table
	cmp r0, #0
	bne .Lprimary_mmu_failed
	bl arm_inv_tlb_el1
	pop {r4-r8,pc}

.Lprimary_mmu_failed:
	b cpu_freeze
END_ASM_FUNC(primary_setup_mmu)
