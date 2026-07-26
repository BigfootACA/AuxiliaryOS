/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM early entry point and initialize
 *
 */

#include<asm.h>
#include<kernel/asm.h>

.section .setup.data,"aw"
fdt_address:
	.globl fdt_address
	.long 0

image_start:
	.globl image_start
	.long 0

.Lkernel_return:
	.ascii "Kernel main should not return"

.balign 0x1000
.section .setup.code,"ax"
DECL_ASM_FUNC(kernel_entry)
	bl setup_stack
	bl clear_bss
	bl do_relocations
	bl install_vectors
	bl kernel_main
	nop
	UNREL_ADDR(.Lkernel_return, r0, r5)
	b panic

DECL_ASM_FUNC(efi_entry)
	push {lr}
	bl clear_bss
	bl do_relocations
	bl efi_main
	pop {lr}
	bx lr

setup_stack:
	UNREL_ADDR(setupstack_end, r7, r5)
	mov sp, r7
	bx lr
	nop

clear_bss:
	push {lr}
	UNREL_ADDR(bss_start, r0, r5)
	UNREL_ADDR(bss_end, r2, r5)
	mov r1, #0
	sub r2, r2, r0
	bl memset
	pop {lr}
	bx lr
	nop

do_relocations:
	push {lr}
	UNREL_ADDR(image_start, r0, r5)
	ldr r0, [r0]
	UNREL_ADDR(reldyn_start, r1, r5)
	UNREL_ADDR(reldyn_end, r2, r5)
	bl do_reloc_rel
	UNREL_ADDR(reladyn_start, r1, r5)
	UNREL_ADDR(reladyn_end, r2, r5)
	bl do_reloc_rela
	pop {lr}
	bx lr
	nop

install_vectors:
	bx lr

#.Lvector_pos:
#	.long vector_table - .Lvector_pos
