/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<hyp.h>

.section .rodata.virt_nv_context_fixture,"a",@progbits
.balign 16
.global native_nv_context_start,native_nv_context_end
native_nv_context_start:
/* Each case has four 16-byte instruction slots: read, write, read-XZR,
 * write-XZR. C computes offsets only within the selected named case. */
.macro context_cases name, reg
.global native_nv_context_\name
native_nv_context_\name:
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
context_cases hcr, hcr_el2
context_cases sp1, sp_el1
context_cases elr, elr_el2
context_cases spsr, spsr_el2
context_cases esr, esr_el2
context_cases far, far_el2
.global native_nv_context_loop,native_nv_context_fault,native_nv_context_handler,native_nv_context_lower
native_nv_context_loop:
	mrs x10, hcr_el2
	msr sp_el1, x10
	add x20, x20, #1
	b native_nv_context_loop
native_nv_context_fault:
	ldr x0, [x11]
	hvc #HYP_HVC_IMM
	b .
native_nv_context_handler:
	mrs x10, elr_el2
	hvc #HYP_HVC_IMM
	b .
native_nv_context_lower:
	msr spsr_el1, x0
	hvc #HYP_HVC_IMM
	b .
native_nv_context_end:

.section .note.GNU-stack,"",@progbits
