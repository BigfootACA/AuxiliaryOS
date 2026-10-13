/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM early entry point and initialize
 *
 */

#include<defines.h>
#include<asm.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>

.section .setup.data,"aw"
DECL_ASM_VAR32(fdt_phy_address,0)
DECL_ASM_VAR32(fdt_virt_address,0)
DECL_ASM_VAR32(image_phy_start,0)
DECL_ASM_VAR32(image_virt_start,VIRT_KERNEL_START)
DECL_ASM_VAR32(boot_status,0)

.Lkernel_return:
	.ascii "Kernel main should not return"

.balign 0x1000
.section .setup.code,"ax"
DECL_ASM_FUNC(enter_kernel)
	mov r11, #0
	bl kernel_main
	nop
	UNREL_ADDR(.Lkernel_return, r0, r5)
	b panic
END_ASM_FUNC(enter_kernel)

DECL_ASM_FUNC(kernel_entry)
	bl setup_stack
	/* TPIDRPRW has an architecturally unknown reset value. */
	mov r0, #0
	mcr p15, 0, r0, c13, c0, 4
	isb
	bl clear_bss
	bl relocate_image
	bl primary_setup_mmu
	bl install_vectors
	b enter_kernel
END_ASM_FUNC(kernel_entry)

DECL_ASM_FUNC(efi_entry)
	push {r0,r1,r4,lr}
	/* Do not retain firmware's private thread pointer in kernel code. */
	mov r0, #0
	mcr p15, 0, r0, c13, c0, 4
	isb
	bl clear_bss
	bl relocate_image
	pop {r0,r1,r4,lr}
	b efi_main
END_ASM_FUNC(efi_entry)

DECL_ASM_FUNC(efi_jump_kernel)
	bl arm_disable_exceptions
	bl setup_stack
	bl primary_setup_mmu
	bl install_vectors
	b enter_kernel
END_ASM_FUNC(efi_jump_kernel)

setup_stack:
	UNREL_ADDR(setupstack_end, r7, r5)
	mov sp, r7
	bx lr
	nop

clear_bss:
	UNREL_ADDR(bss_start, r0, r5)
	UNREL_ADDR(bss_end, r1, r5)
	mov r2, #0
1:	cmp r0, r1
	beq 2f
	strb r2, [r0], #1
	b 1b
2:
	bx lr
	nop

relocate_image:
	push {r4-r6,lr}
	UNREL_ADDR(image_virt_start, r5, r4)
	UNREL_ADDR(image_phy_start, r6, r4)
	ldr r0, [r5]
	ldr r1, [r6]
	str r1, [r5]
	bl do_relocations
	pop {r4-r6,pc}

// input: r0 = old image address, r1 = new image address
DECL_ASM_FUNC(do_relocations)
	push {r0-r4,lr}
	UNREL_ADDR(reldyn_start, r2, r4)
	UNREL_ADDR(reldyn_end, r3, r4)
	bl do_reloc_rel
	ldr r0, [sp]
	ldr r1, [sp, #4]
	UNREL_ADDR(reladyn_start, r2, r4)
	UNREL_ADDR(reladyn_end, r3, r4)
	bl do_reloc_rela
	pop {r0-r4,pc}
END_ASM_FUNC(do_relocations)

install_vectors:
	b arm_install_vectors

#.Lvector_pos:
#	.long vector_table - .Lvector_pos
