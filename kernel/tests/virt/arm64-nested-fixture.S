/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<hyp.h>
#include"arm64-nested-contract.h"

.section .rodata.virt_nested_fixture,"a",@progbits
.balign 16
.global native_nested_start,native_nested_end,native_nested_probe
.global native_nested_read_el2,native_nested_write_el2,native_nested_read_lower
.global native_nested_read_stack,native_nested_translate,native_nested_tlbi,native_nested_eret
.global native_nested_load,native_nested_spin,native_nested_vectors
.global native_nested_read_esr,native_nested_write_esr,native_nested_read_far,native_nested_write_far
.global native_nested_read_esr2,native_nested_write_esr2,native_nested_read_far2,native_nested_write_far2
.global native_nested_lower_sctlr,native_nested_lower_ttbr,native_nested_lower_tcr,native_nested_lower_mair
.global native_nested_cache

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
native_nested_lower_sctlr:
	mrs x10,sctlr_el1
	hvc #HYP_HVC_IMM
	b .
native_nested_lower_ttbr:
	mrs x10,ttbr0_el1
	hvc #HYP_HVC_IMM
	b .
native_nested_lower_tcr:
	mrs x10,tcr_el1
	hvc #HYP_HVC_IMM
	b .
native_nested_lower_mair:
	mrs x10,mair_el1
	hvc #HYP_HVC_IMM
	b .
native_nested_read_esr:
	mrs x10, esr_el1
	hvc #HYP_HVC_IMM
	b .
native_nested_write_esr:
	msr esr_el1, x11
	hvc #HYP_HVC_IMM
	b .
native_nested_read_far:
	mrs x10, far_el1
	hvc #HYP_HVC_IMM
	b .
native_nested_write_far:
	msr far_el1, x11
	hvc #HYP_HVC_IMM
	b .
native_nested_read_esr2:
	mrs x10, esr_el2
	hvc #HYP_HVC_IMM
	b .
native_nested_write_esr2:
	msr esr_el2, x11
	hvc #HYP_HVC_IMM
	b .
native_nested_read_far2:
	mrs x10, far_el2
	hvc #HYP_HVC_IMM
	b .
native_nested_write_far2:
	msr far_el2, x11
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
native_nested_cache:
	dc cvau,x0
	ic ivau,x0
	ldr x11,[x0]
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
	mov x24, #NV_TEST_FAULT_MARKER
	hvc #HYP_HVC_IMM
	b .
native_nested_end:

.section .note.GNU-stack,"",@progbits
