/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 early virtual memory MMU initialize
 *
 */

#include<defines.h>
#include<asm.h>
#include<limits.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>
#include<kernel/soc/cpu.h>
#include<reference/sctlr.h>
#include<secondary.h>

// output: $x0 = (uint64_t)virt_offset
DECL_ASM_FUNC(switch_to_virt)
	/*
	 * This helper is called immediately after SCTLR.M is enabled while SP
	 * still contains a physical startup-stack address.  Do not touch the
	 * stack until the caller has installed its virtual alias.  x16/x17 are
	 * intra-procedure-call scratch registers, so the argument registers remain
	 * intact for both primary and secondary callers.
	 */
	mov x16, #VIRT_KERNEL_START
	adrp x17, image_phy_start
	add x17, x17, #:lo12:image_phy_start
	ldr x17, [x17]
	sub x0, x16, x17

	// fixup lr to virtual
	add x30, x30, x0
	ret // goto virt
END_ASM_FUNC(switch_to_virt)

DECL_ASM_FUNC(primary_setup_mmu)
	push6(x0,x1,x2,x3,x29,x30)

	bl arm_inv_tlb_el1
	set_boot_status(0x7510)

	// do early relocations
	adrp x2, image_virt_start
	add x2, x2, #:lo12:image_virt_start
	adrp x3, image_phy_start
	add x3, x3, #:lo12:image_phy_start
	ldr x0, [x2]
	ldr x1, [x3]
	str x1, [x2]
	bl do_relocations
	set_boot_status(0x7520)

	// build mmu page table and enable
	bl mmu_early_init_table
	set_boot_status(0x7530)
	mov x20, #BOOT_STATUS_PRE_MMU_FAIL
	cbz w0, 1f
	b boot_failed
	1:
	set_boot_status(0x7540)

	// jump virtual kernel address
	bl switch_to_virt
	set_boot_status(0x7550)

	// fix sp and lr
	mov x1, sp
	add x1, x1, x0
	mov sp, x1
	ldr x1, [sp, #0x8]
	add x1, x1, x0
	str x1, [sp, #0x8]
	set_boot_status(0x7560)

	// do post relocations
	adrp x1, image_phy_start
	add x1, x1, #:lo12:image_phy_start
	adrp x2, image_virt_start
	add x2, x2, #:lo12:image_virt_start
	ldr x0, [x1]
	mov x1, #VIRT_KERNEL_START
	str x1, [x2]
	bl do_relocations
	set_boot_status(0x7570)

	// clean old mmu table
	bl mmu_early_init_post_table
	mov x20, #BOOT_STATUS_PRE_MMU_FAIL
	cbz w0, 1f
	b boot_failed
	1:
	set_boot_status(0x7580)

	// invalidate tlb
	bl arm_inv_tlb_el1
	set_boot_status(0x7590)

	pop6(x0,x1,x2,x3,x29,x30)
	ret
END_ASM_FUNC(primary_setup_mmu)

// input: $x0 = (arm64_secondary_data*) physical pointer
DECL_ASM_FUNC(secondary_setup_mmu)
	push6(x0,x1,x2,x3,x29,x30)
	/* Discard stale lines before cached reads of the uncached call frames. */
	ldr x1, [x0, #SECONDARY_STACK_PHYS]
	ldr x2, [x0, #SECONDARY_STACK_SIZE]
	sub x2, x1, x2
	mrs x3, ctr_el0
	ubfx x3, x3, #16, #4
	mov x4, #4
	lsl x3, x4, x3
	sub x4, x3, #1
	bic x2, x2, x4
.Lsecondary_stack_invalidate:
	dc ivac, x2
	add x2, x2, x3
	cmp x2, x1
	b.lo .Lsecondary_stack_invalidate
	dsb sy

	// load register
	ldr x1, [x0, #SECONDARY_TTBR0]
	msr ttbr0_el1, x1
	ldr x1, [x0, #SECONDARY_TTBR1]
	msr ttbr1_el1, x1
	ldr x1, [x0, #SECONDARY_TCR]
	msr tcr_el1, x1
	ldr x1, [x0, #SECONDARY_MAIR]
	msr mair_el1, x1
	/* Drop reset-time translations before they can shadow the new tables. */
	bl arm_inv_tlb_local_el1
	dsb sy
	isb

	// enable mmu
	mrs x1, sctlr_el1
	orr x1, x1, #BIT(SCTLR_SA_BIT_OFF)
	orr x1, x1, #BIT(SCTLR_I_BIT_OFF)
	orr x1, x1, #BIT(SCTLR_C_BIT_OFF)
	orr x1, x1, #BIT(SCTLR_M_BIT_OFF)
	msr sctlr_el1, x1
	isb

	// jump virtual kernel address
	ldr x8, [x0, #SECONDARY_VIRT_OFFSET]
	adr x1, .Lsecondary_mmu_virtual
	add x1, x1, x8
	br x1
.Lsecondary_mmu_virtual:
	adrp x0, arm64_secondary_boot
	add x0, x0, #:lo12:arm64_secondary_boot

	// fix sp and lr
	ldr x1, [x0, #SECONDARY_STACK_VIRT]
	ldr x2, [x0, #SECONDARY_STACK_PHYS]
	sub x0, x1, x2
	mov x1, sp
	add x1, x1, x0
	mov sp, x1
	ldr x1, [sp, #0x8]
	add x1, x1, x8
	str x1, [sp, #0x8]

	// clean old mmu table
	bl mmu_early_init_post_table
	cbz w0, .Lsecondary_mmu_table_ready
	b cpu_freeze
.Lsecondary_mmu_table_ready:

	bl arm_inv_tlb_local_el1

	pop6(x0,x1,x2,x3,x29,x30)
	ret
END_ASM_FUNC(secondary_setup_mmu)
