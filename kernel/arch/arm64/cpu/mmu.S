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

// input: $x0 = (cpu*) physical pointer
DECL_ASM_FUNC(secondary_setup_mmu)
	push6(x0,x1,x2,x3,x29,x30)
	/* Cached reads must not see stale lines for the uncached startup frame. */
	ldr x0, [sp, #0x20]
	ldr x1, [x0, #CPU_OFF_STACK_PHYS_MEM]
	ldr x2, [x0, #CPU_OFF_STACK_SIZE]
	mov x0, x1
	mov x1, x2
	bl cache_inv_data

	// load register
	adrp x1, mmu_linear_table
	add x1, x1, #:lo12:mmu_linear_table
	ldr x1, [x1]
	msr ttbr0_el1, x1
	adrp x1, mmu_virtual_table
	add x1, x1, #:lo12:mmu_virtual_table
	ldr x1, [x1]
	msr ttbr1_el1, x1
	adrp x1, arm64_default_tcr
	add x1, x1, #:lo12:arm64_default_tcr
	ldr x1, [x1]
	msr tcr_el1, x1
	adrp x1, arm64_default_mair
	add x1, x1, #:lo12:arm64_default_mair
	ldr x1, [x1]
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
	bl switch_to_virt
	/* cpu_get_by_id_nostack only clobbers x0-x7. */
	mov x8, x0

	// load cpu virt address
	mrs x0, mpidr_el1
	adrp x1, cpus_virt_map
	add x1, x1, #:lo12:cpus_virt_map
	bl cpu_get_by_id_nostack
	cbnz x0, .Lsecondary_mmu_cpu_found
	b cpu_freeze
.Lsecondary_mmu_cpu_found:

	// fix sp and lr
	ldr x1, [x0, #CPU_OFF_STACK_VIRT_START]
	ldr x2, [x0, #CPU_OFF_STACK_PHYS_START]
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
