/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<asm.h>
#include<kernel/core/asm.h>

.section .text,"ax",@progbits

/*
 * Run one load through a private vector table. A PAN permission fault is
 * recorded and skipped; every other vector is recorded separately.
 */
DECL_ASM_FUNC(arm64_pan_probe)
	stp x29, x30, [sp, #-16]!
	mov x29, sp
	stp x19, x20, [sp, #-16]!
	stp x21, x22, [sp, #-16]!
	mov x19, x1
	mov x21, x0
	mrs x20, vbar_el1
	mrs x22, daif
	msr daifset, #0xf
	str xzr, [x19, #0]
	adr x0, pan_test_vectors
	msr vbar_el1, x0
	isb
	ldr w0, [x21]
	str x0, [x19, #24]
	b .Lpan_probe_done

.Lpan_probe_sync:
	stp x0, x1, [sp, #-16]!
	mov x2, #1
	str x2, [x19, #0]
	mrs x2, esr_el1
	str x2, [x19, #8]
	mrs x2, far_el1
	str x2, [x19, #16]
	mrs x2, elr_el1
	add x2, x2, #4
	msr elr_el1, x2
	ldp x0, x1, [sp], #16
	eret

.Lpan_probe_other:
	stp x0, x1, [sp, #-16]!
	mov x2, #2
	str x2, [x19, #0]
	mrs x2, esr_el1
	str x2, [x19, #8]
	mrs x2, far_el1
	str x2, [x19, #16]
	mrs x2, elr_el1
	add x2, x2, #4
	msr elr_el1, x2
	ldp x0, x1, [sp], #16
	eret

.Lpan_probe_done:
	msr vbar_el1, x20
	msr daif, x22
	isb
	ldp x21, x22, [sp], #16
	ldp x19, x20, [sp], #16
	ldp x29, x30, [sp], #16
	ret
END_ASM_FUNC(arm64_pan_probe)

.macro pan_test_vector target
	.balign 0x80
	b \target
.endm

.balign 0x800
pan_test_vectors:
	pan_test_vector .Lpan_probe_other
	pan_test_vector .Lpan_probe_other
	pan_test_vector .Lpan_probe_other
	pan_test_vector .Lpan_probe_other
	pan_test_vector .Lpan_probe_sync
	pan_test_vector .Lpan_probe_other
	pan_test_vector .Lpan_probe_other
	pan_test_vector .Lpan_probe_other
	pan_test_vector .Lpan_probe_other
	pan_test_vector .Lpan_probe_other
	pan_test_vector .Lpan_probe_other
	pan_test_vector .Lpan_probe_other
	pan_test_vector .Lpan_probe_other
	pan_test_vector .Lpan_probe_other
	pan_test_vector .Lpan_probe_other
	pan_test_vector .Lpan_probe_other
