/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 early entry point and initialize
 *
 */

#include<defines.h>
#include<asm.h>
#include<limits.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>
#include<efi/efi_status.h>
#include<reference/sctlr.h>
#include<arch/arm64/pan-asm.h>

/*
 * Load the address of a symbol that may be far away.
 *
 * adr only reaches +-1MB, which is not enough to get from .setup.code at the
 * front of the image to .rela.dyn, .setup.stack or .bss at the back once the
 * kernel grows past a megabyte of text and rodata. adrp+add reaches +-4GB and
 * is equally position independent, which matters because this code runs
 * before relocations have been applied.
 */
.macro adr_l, reg, sym
	adrp \reg, \sym
	add  \reg, \reg, #:lo12:\sym
.endm

.section .setup.data,"aw",@progbits
DECL_ASM_VAR64(fdt_phy_address,0)
DECL_ASM_VAR64(fdt_phy_size,0)
DECL_ASM_VAR64(fdt_virt_address,0)
DECL_ASM_VAR64(image_phy_start,0)
DECL_ASM_VAR64(image_virt_start,0)
DECL_ASM_VAR64(cpu_real_el,0)
DECL_ASM_VAR64(boot_status,0)

.Lkernel_return:
	.ascii "Kernel main should not return"

.balign 0x1000
.section .mmu.data,"aw",@progbits
/* Bootstrap tables until mapped RAM is available to the buddy allocator. */
DECL_ASM_SPACE_SIZE(mmu_tbl,0x40000)
DECL_ASM_VAR64(mmu_tbl_usage,0)

.balign 0x1000
.section .setup.code,"ax",@progbits
DECL_ASM_FUNC(arm64_register_policy)
	mov x16, #0x300000
	msr cpacr_el1, x16
	msr cntkctl_el1, xzr
	mrs x16, id_aa64dfr0_el1
	ubfx x16, x16, #8, #4
	cbz x16, 1f
	cmp x16, #15
	b.eq 1f
	msr pmuserenr_el0, xzr
1:
	mov x16, #(1<<12)
	msr mdscr_el1, x16
	dsb sy
	isb
	ret
END_ASM_FUNC(arm64_register_policy)

DECL_ASM_FUNC(enter_kernel)
	mov x2, sp
	bl arm_elx_to_el1
	mov sp, x2
	bl arm64_register_policy
	set_boot_status(0x8000)
	mov x29, #0
	bl kernel_main
	nop
	set_boot_status(0x8FFF)
	adr x0, .Lkernel_return
	b panic
END_ASM_FUNC(enter_kernel)

DECL_ASM_FUNC(kernel_entry)
	/* TPIDR_EL1 has an architecturally unknown reset value. */
	msr tpidr_el1, xzr
	isb
	set_boot_status(0x7000)
	bl check_cpu_id
	set_boot_status(0x7100)
	bl primary_setup_stack
	set_boot_status(0x7200)
	bl setup_cpu
	set_boot_status(0x7300)
	bl clear_bss
	set_boot_status(0x7400)
	/* A direct firmware entry at EL3 must install the monitor from EL2. */
	bl arm_el3_to_el2
	mov x0, #0
	bl hyp_init
	set_boot_status(0x7500)
	bl primary_setup_mmu
	set_boot_status(0x7600)
	bl install_vectors
	set_boot_status(0x7FFF)
	b enter_kernel
END_ASM_FUNC(kernel_entry)

// input:  $x0 = (EFI_HANDLE*), $x1 = (EFI_SYSTEM_TABLE*)
// output: $x0 = (EFI_STATUS)
DECL_ASM_FUNC(efi_set_rwx)
	push6(x1,x2,x3,x4,x29,x30)

	cbz x0, 1f
	cbz x1, 1f
	ldr x2, [x1, #0x60]  // $x2 = ((EFI_SYSTEM_TABLE)$1)->BootServices
	cbz x2, 1f
	ldr x3, [x2, #0x140] // $x3 = ((EFI_BOOT_SERVICES*)$2)->LocateProtocol
	cbz x3, 1f

	sub sp, sp, #0x10
	adr x0, .Lcpu_guid
	mov x1, #0
	mov x2, sp
	blr x3 // LocateProtocol(.Lcpu_guid, 0, $sp)
	ldr x4, [sp]
	add sp, sp, #0x10
	cbnz x0, 1f // EFI_ERROR
	mov x0, #EFI_LOAD_ERROR
	cbz x4, 1f // Interface

	mov x0, x4
	ldr x4, [x0, #0x38] // $x5 = ((EFI_CPU_ARCH_PROTOCOL*)$x4)->SetMemoryAttributes
	adr x1, image_phy_start
	ldr x1, [x1]
	ldr x2, =kernel_start
	ldr x3, =kernel_end
	sub x2, x3, x2
	mov x3, #8
	blr x4 // SetMemoryAttributes($x4, image_phy_start, kernel_end - kernel_start, 8)

1:
	pop6(x1,x2,x3,x4,x29,x30)
	ret
.Lcpu_guid:
	.quad 0x11d46f4226baccb1
	.quad 0x81883cc78000e7bc
END_ASM_FUNC(efi_set_rwx)

// input:  $x0 = (EFI_HANDLE*), $x1 = (EFI_SYSTEM_TABLE*)
DECL_ASM_FUNC(efi_entry)
	push4(x0,x1,x29,x30)
	bl efi_set_rwx
	/* Firmware owns TPIDR_EL1 until ExitBootServices. */
	bl clear_bss
	mov x0, #0
	adr x2, image_virt_start
	adr x3, image_phy_start
	ldr x0, [x2]
	ldr x1, [x3]
	str x1, [x2]
	bl do_relocations
	pop4(x0,x1,x29,x30)
	b efi_main
END_ASM_FUNC(efi_entry)

// input:  $x0 = (EFI_HANDLE*), $x1 = (EFI_SYSTEM_TABLE*)
DECL_ASM_FUNC(efi_jump_kernel)
	/* Boot services and their thread context are no longer live. */
	msr daifset, #DAIF_WR_ALL
	msr tpidr_el1, xzr
	isb
	bl primary_setup_stack
	bl setup_cpu
	/* Keep the EFI handoff robust if firmware entered above EL2. */
	bl arm_el3_to_el2
	mov x0, #0
	bl hyp_init
	bl primary_setup_mmu
	bl install_vectors
	mov x29, #0
	mov x30, #0
	b enter_kernel
END_ASM_FUNC(efi_jump_kernel)

DECL_ASM_FUNC(check_cpu_id)
	mrs x5, mpidr_el1
	and x4, x5, #3
	mov x20, #BOOT_STATUS_BAD_CPU
	cbnz x4, boot_failed
	ret
END_ASM_FUNC(check_cpu_id)

DECL_ASM_FUNC(primary_setup_stack)
	adr_l x5, setupstack_end
	mov sp, x5
	msr sp_el0, x5
	mov x5, #0x1145
	mov x6, #0
	stp x5, x6, [sp, #-0x10]!
	/* Publish the marker before setup_cpu adds its own saved frame. */
	mov x6, sp
	dc civac, x6
	dsb sy
	ret
END_ASM_FUNC(primary_setup_stack)

DECL_ASM_FUNC(setup_cpu)
	push4(x0,x1,x29,x30)
	/*
	 * The frame was written while the firmware D-cache was enabled, but the
	 * matching pop runs after SCTLR.C is cleared. Clean both ends before that
	 * transition so even a frame crossing a cache-line boundary reaches PoC.
	 */
	mov x0, sp
	dc civac, x0
	add x0, sp, #0x1f
	dc civac, x0
	dsb sy
	CHECK_EL(x0)
3:	/* Normalize only the current EL; lower banks depend on HCR_EL2.E2H. */
	movz x0, #0x0830
	movk x0, #0x30c5, lsl #16
	msr sctlr_el3, x0
	b 4f
2:	/* Do not inherit firmware WXN, endianness, MTE or PAC policy. */
	movz x0, #0x0830
	movk x0, #0x30c5, lsl #16
	msr sctlr_el2, x0
	b 4f
1:	/* Linux INIT_SCTLR_EL1_MMU_OFF for a little-endian kernel. */
	movz x0, #0x0800
	movk x0, #0x3050, lsl #16
	msr sctlr_el1, x0
	arm64_sctlr_pan_policy sctlr_el1,x0,x1
4:
	isb
	bl arm_disable_interrupts
	mrs x0, CurrentEL
	cmp x0, #AARCH64_EL1
	b.ne 5f
	bl arm64_register_policy
	arm64_enable_pan x0
5:
	dsb sy
	isb
	pop4(x0,x1,x29,x30)
	ret
END_ASM_FUNC(setup_cpu)

/* Normalize a secondary before it reads shared state or installs its stack. */
DECL_ASM_FUNC(setup_secondary_cpu)
	/* A secondary may start with an arbitrary firmware-owned value. */
	msr tpidr_el1, xzr
	isb
	CHECK_EL(x0)
3:	/* Normalize only the current EL; lower banks depend on HCR_EL2.E2H. */
	movz x0, #0x0830
	movk x0, #0x30c5, lsl #16
	msr sctlr_el3, x0
	b 4f
2:	/* Do not inherit firmware WXN, endianness, MTE or PAC policy. */
	movz x0, #0x0830
	movk x0, #0x30c5, lsl #16
	msr sctlr_el2, x0
	b 4f
1:	/* Linux INIT_SCTLR_EL1_MMU_OFF for a little-endian kernel. */
	movz x0, #0x0800
	movk x0, #0x3050, lsl #16
	msr sctlr_el1, x0
	arm64_sctlr_pan_policy sctlr_el1,x0,x1
4:
	isb
	msr daifset, #DAIF_WR_ALL
	mrs x0, CurrentEL
	cmp x0, #AARCH64_EL1
	b.ne 5f
	arm64_enable_pan x0
	/* No stack is available to save the entry return address. */
	b arm64_register_policy
5:
	dsb sy
	isb
	ret
END_ASM_FUNC(setup_secondary_cpu)

DECL_ASM_FUNC(clear_bss)
	push6(x0,x1,x2,x3,x29,x30)
	adr_l x0, bss_start
	adr_l x3, bss_end
	mov x1, #0
	sub x2, x3, x0
	bl __memset_fallback
	pop6(x0,x1,x2,x3,x29,x30)
	ret
END_ASM_FUNC(clear_bss)

// input: $x0 = (uint64_t)old_address, $x1 = (uint64_t)new_address
DECL_ASM_FUNC(do_relocations)
	push6(x0,x1,x2,x3,x29,x30)

	adr_l x2, reldyn_start
	adr_l x3, reldyn_end
	bl do_reloc_rel

	ldp x0, x1, [sp, #0x20]
	adr_l x2, reladyn_start
	adr_l x3, reladyn_end
	bl do_reloc_rela

	pop6(x0,x1,x2,x3,x29,x30)
	ret
END_ASM_FUNC(do_relocations)

DECL_ASM_FUNC(install_vectors)
	push2(x0,x1)
	adr_l x1, vector_table
	msr vbar_el1, x1
	/* Keep IRQs masked until the controller and scheduler are ready. */
	isb
	pop2(x0,x1)
	ret
END_ASM_FUNC(install_vectors)

DECL_ASM_FUNC(boot_failed)
	adr x10, boot_status
	str x20, [x10]
	dmb sy
	b cpu_freeze
END_ASM_FUNC(boot_failed)
