/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<asm.h>
#include<kernel/core/asm.h>
#include<hyp.h>
#include"hyp-scope.h"
#include"hyp-vcpu.h"

.section .hyp.text,"ax",@progbits

/* x1=immutable ESR; guest integer frame at SP. Return native_assist_result.
 * x0-x5/LR are scratch; x1 and the caller's x6 policy remain available.
 * The effective S1 control vector is leased by the opting-in client.
 * No physical EL2 register or shared MMU model is written. Nonzero changed
 * vectors still exit unless restoring the separately leased entry vector;
 * canonical zero needs its own explicit run policy. */
DECL_ASM_FUNC(hyp_vcpu_emulate_register)
	mov x0, x30
	tbz x1, #25, .Lregister_unhandled
	lsr x2, x1, #32
	cbnz x2, .Lregister_unhandled
	ubfx x2, x1, #0, #25
	bic x2, x2, #(31<<5)
	bic x2, x2, #1
	ldr x3, =NATIVE_NV_SCTLR_ISS
	cmp x2, x3
	b.eq .Lregister_sctlr
	ldr x3, =NATIVE_NV_VBAR_ISS
	cmp x2, x3
	b.eq .Lregister_vbar
	tbz x6, #NRUN_NV_REGISTERS_BIT, .Lregister_unhandled
	ldr x3, =NATIVE_NV_TPIDR_ISS
	cmp x2, x3
	b.ne .Lregister_unhandled
	add x5, sp, #HYP_VECTOR_FRAME_SIZE
	add x5, x5, #HYP_CONTEXT_SIZE
	ldr x5, [x5, #HYP_SCOPE_CONTEXT]
	tbz x1, #0, .Lregister_tpidr_write
	ldr x3, [x5, #(NATIVE_VCPU_GUEST+NBANK_TPIDR_EL2)]
	b .Lregister_read
.Lregister_tpidr_write:
	bl .Lregister_operand
	mrs x4, cnthp_ctl_el2
	tbnz x4, #2, .Lregister_expired
	str x3, [x5, #(NATIVE_VCPU_GUEST+NBANK_TPIDR_EL2)]
	b .Lregister_done
.Lregister_vbar:
	tbz x1, #0, .Lregister_vbar_write
	tbz x6, #NRUN_NV_REGISTERS_BIT, .Lregister_unhandled
	mrs x3, vbar_el1
	b .Lregister_read
.Lregister_vbar_write:
	bl .Lregister_operand
	bic x3, x3, #0x7ff
	cbnz x3, .Lregister_vbar_identical
	tbnz x6, #NRUN_NV_ZERO_VBAR_BIT, .Lregister_vbar_commit
.Lregister_vbar_identical:
	tbz x6, #NRUN_NV_RESTORE_VBAR_BIT, .Lregister_vbar_current
	cbz x3, .Lregister_vbar_current
	add x5, sp, #HYP_VECTOR_FRAME_SIZE
	add x5, x5, #HYP_CONTEXT_SIZE
	ldr x5, [x5, #HYP_SCOPE_CONTEXT]
	ldr x4, [x5, #NCTX_VBAR_RESTORE]
	cmp x3, x4
	b.eq .Lregister_vbar_commit
.Lregister_vbar_current:
	tbz x6, #NRUN_NV_REGISTERS_BIT, .Lregister_unhandled
	mrs x4, vbar_el1
	cmp x3, x4
	b.ne .Lregister_unhandled
.Lregister_vbar_commit:
	mrs x4, cnthp_ctl_el2
	tbnz x4, #2, .Lregister_expired
	msr vbar_el1, x3
	b .Lregister_done
.Lregister_sctlr:
	/* Read/thread assistance alone never authorizes a write. The separate
	 * write policy requires a leased snapshot and prior client notification. */
	tbz x1, #0, .Lregister_sctlr_write_policy
	tbz x6, #NRUN_NV_REGISTERS_BIT, .Lregister_unhandled
	b .Lregister_sctlr_convert
.Lregister_sctlr_write_policy:
	tbz x6, #NRUN_NV_SCTLR_WRITES_BIT, .Lregister_unhandled
.Lregister_sctlr_convert:
	/* Inverse conversion is exact only for the common supported vector. */
	mrs x2, sctlr_el1
	mov x5, x2
	ldr x4, =NATIVE_NV_SCTLR_COMMON
	and x3, x2, x4
	bic x2, x2, x4
	ldr x4, =NATIVE_NV_SCTLR_EL1_RES1
	cmp x2, x4
	b.ne .Lregister_unhandled
	ldr x4, =NATIVE_NV_SCTLR_EL2_RES1
	orr x3, x3, x4
	tbnz x1, #0, .Lregister_read
	mov x2, x3
	bl .Lregister_operand
	ldr x4, =NATIVE_NV_SCTLR_EL2_RES1
	orr x3, x3, x4
	cmp x3, x2
	b.ne .Lregister_unhandled
	/* Preserve the architectural write even when the complete vector is
	 * unchanged. No shared client register or physical EL2 bank is changed. */
	mrs x4, cnthp_ctl_el2
	tbnz x4, #2, .Lregister_expired
	msr sctlr_el1, x5
	b .Lregister_done
.Lregister_read:
	mrs x4, cnthp_ctl_el2
	tbnz x4, #2, .Lregister_expired
	ubfx x4, x1, #5, #5
	cmp x4, #31
	b.eq .Lregister_done
	str x3, [sp, x4, lsl #3]
.Lregister_done:
	mov x30, x0
	mov w0, #NASSIST_COMPLETED
	ret
.Lregister_unhandled:
	mov x30, x0
	mov w0, wzr
	ret
.Lregister_expired:
	mov x30, x0
	mov w0, #NASSIST_EXPIRED
	ret
.Lregister_operand:
	/* The outer return address remains in x0 across this local leaf. */
	ubfx x4, x1, #5, #5
	cmp x4, #31
	b.eq .Lregister_zero
	ldr x3, [sp, x4, lsl #3]
	ret
.Lregister_zero:
	mov x3, xzr
	ret
END_ASM_FUNC(hyp_vcpu_emulate_register)

.section .note.GNU-stack,"",@progbits
