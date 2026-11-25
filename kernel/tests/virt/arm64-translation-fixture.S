/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<hyp.h>

.section .rodata.virt_translation_fixture,"a",@progbits
.balign 16
.global native_translation_start,native_translation_end,native_translation_first
.global native_translation_changed,native_translation_changed_write,native_translation_loop
.global native_translation_pou,native_translation_pou_ic,native_translation_pou_read,native_translation_setway

.macro translation_values
	ldp x9, x10, [x0]
	ldp x11, x12, [x0, #16]
	ldr x13, [x0, #32]
.endm

native_translation_start:
	translation_values
native_translation_first:
	msr sctlr_el1, x9
	msr tcr_el1, x10
	msr ttbr0_el1, x11
	msr ttbr1_el1, xzr
	msr mair_el1, x13
	isb
	mrs x14, sctlr_el1
	mrs x15, tcr_el1
	mrs x16, ttbr0_el1
	mrs x17, ttbr1_el1
	mrs x18, mair_el1
	cbz x1, .Ltranslation_hvc
	ldr x19, [x1]
.Ltranslation_hvc:
	hvc #HYP_HVC_IMM
	b .

native_translation_changed:
	translation_values
	eor x9, x9, #(1<<12)
native_translation_changed_write:
	msr sctlr_el1, x9
	hvc #HYP_HVC_IMM
	b .

native_translation_loop:
	translation_values
	mov x20, #0
.Ltranslation_loop:
	msr sctlr_el1, x9
	msr tcr_el1, x10
	msr ttbr0_el1, x11
	msr ttbr1_el1, xzr
	msr mair_el1, x13
	isb
	add x20, x20, #1
	b .Ltranslation_loop

native_translation_pou:
	dc cvau, x0
	dsb ish
native_translation_pou_ic:
	ic ivau, x0
	dsb ish
	isb
native_translation_pou_read:
	ldr x19, [x0]
	hvc #HYP_HVC_IMM
	b .

native_translation_setway:
	dc isw, xzr
	hvc #HYP_HVC_IMM
	b .
native_translation_end:

.section .note.GNU-stack,"",@progbits
