/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<hyp.h>
#include"arm64-nested-contract.h"

.section .rodata.virt_nested_fixture,"a",@progbits
.balign 16
.global native_nested_start,native_nested_end,native_nested_probe
.global native_nested_read_el2,native_nested_write_el2,native_nested_read_lower
.global native_nested_read_stack,native_nested_translate,native_nested_tlbi,native_nested_eret
.global native_nested_load,native_nested_spin,native_nested_vectors

native_nested_start:
native_nested_probe:
	mrs x9, CurrentEL
	movi v8.16b, #0x5a
	hvc #HYP_HVC_IMM
	b .
native_nested_read_el2:
	mrs x10, sctlr_el2
	hvc #HYP_HVC_IMM
	b .
native_nested_write_el2:
	msr hcr_el2, x11
	hvc #HYP_HVC_IMM
	b .
native_nested_read_lower:
	mrs x10, vbar_el1
	hvc #HYP_HVC_IMM
	b .
native_nested_read_stack:
	mrs x10, sp_el1
	hvc #HYP_HVC_IMM
	b .
native_nested_translate:
	at s1e1r, x0
	hvc #HYP_HVC_IMM
	b .
native_nested_tlbi:
	tlbi alle2is
	hvc #HYP_HVC_IMM
	b .
native_nested_eret:
	eret
	hvc #HYP_HVC_IMM
	b .
native_nested_load:
	ldr x11, [x0]
	mrs x9, CurrentEL
	hvc #HYP_HVC_IMM
	b .
native_nested_spin:
	add x20, x20, #1
	b native_nested_spin

.balign 4096
native_nested_vectors:
.rept 16
	b .Lnested_fault
	.space 124
.endr
.Lnested_fault:
	mrs x22, esr_el1
	mrs x23, far_el1
	mov x24, #NV_TEST_FAULT_MARKER
	hvc #HYP_HVC_IMM
	b .
native_nested_end:

.section .note.GNU-stack,"",@progbits
