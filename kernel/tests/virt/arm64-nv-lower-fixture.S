/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<hyp.h>
.section .rodata.virt_nv_lower_fixture,"a",@progbits
.balign 16
.global native_nv_lower_start,native_nv_lower_end
native_nv_lower_start:
/* Four16-byte slots per named register: read/write/read-XZR/write-XZR. */
.macro lower_cases name, reg
.global native_nv_lower_\name
native_nv_lower_\name:
	mrs x10, \reg
	hvc #HYP_HVC_IMM
	b .
	nop
	msr \reg, x0
	hvc #HYP_HVC_IMM
	b .
	nop
	mrs xzr, \reg
	hvc #HYP_HVC_IMM
	b .
	nop
	msr \reg, xzr
	hvc #HYP_HVC_IMM
	b .
	nop
.endm
lower_cases sctlr, sctlr_el1
lower_cases ttbr0, ttbr0_el1
lower_cases ttbr1, ttbr1_el1
lower_cases tcr, tcr_el1
lower_cases mair, mair_el1
.global native_nv_lower_prime,native_nv_lower_loop,native_nv_lower_tlbi,native_nv_lower_fault,native_nv_lower_handler
.global native_nv_lower_plain_loop
native_nv_lower_prime:
	hvc #HYP_HVC_IMM
	b .
native_nv_lower_loop:
	mrs x10, sctlr_el1
	msr sctlr_el1, x10
	add x20, x20, #1
	b native_nv_lower_loop
native_nv_lower_plain_loop:
	tlbi vmalle1
	add x20, x20, #1
	b native_nv_lower_plain_loop
native_nv_lower_tlbi:
	tlbi vmalle1
	hvc #HYP_HVC_IMM
	b .
native_nv_lower_fault:
	ldr x0, [x11]
	hvc #HYP_HVC_IMM
	b .
native_nv_lower_handler:
	mrs x10, tcr_el1
	hvc #HYP_HVC_IMM
	b .
native_nv_lower_end:
.section .note.GNU-stack,"",@progbits
