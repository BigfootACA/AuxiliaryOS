/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Called with the guest integer frame at SP; no host bank is installed. */
#include<asm.h>
#include<kernel/core/asm.h>
#include<hyp.h>
#include"hyp-vcpu.h"
#include"hyp-fixup.h"

.section .hyp.text,"ax",@progbits

/* x1=ESR. Return native_assist_result; COMPLETED only after authorized AT.
 * Scratch x0-x5/LR are already retained in the enclosing vector frame.
 * Linux KVM __kvm_at_s1e2 uses S1E1 under NV/NV1 for the same S1 regime.
 * The additional S12 walk denies final unowned/readonly backing without
 * publishing its host PA. A separately negotiated policy can complete only
 * local translation faults; all S2, PTW and other failures still exit. */
DECL_ASM_FUNC(hyp_vcpu_emulate_at)
	tbz x1, #25, .Lat_unhandled
	lsr x2, x1, #32
	cbnz x2, .Lat_unhandled
	ubfx x2, x1, #0, #25
	bic x2, x2, #(31<<5)
	bic x2, x2, #(1<<17)
	ldr x3, =NATIVE_AT_EL2_ISS
	cmp x2, x3
	b.ne .Lat_unhandled
	mrs x2, sctlr_el1
	tbz x2, #0, .Lat_unhandled
	tbz x2, #2, .Lat_unhandled
	mrs x2, cnthp_ctl_el2
	tbnz x2, #2, .Lat_expired
	and x5, x1, #(1<<17)
	ubfx x2, x1, #5, #5
	cmp x2, #31
	b.eq .Lat_zero
	ldr x2, [sp, x2, lsl #3]
	b .Lat_operand
.Lat_zero:
	mov x2, xzr
.Lat_operand:
	mrs x3, par_el1
	cbnz x5, .Lat_s1_write
.Lat_s1_read_insn:
	at s1e1r, x2
	b .Lat_s1_result
.Lat_s1_write:
.Lat_s1_write_insn:
	at s1e1w, x2
.Lat_s1_result:
	isb
	mrs x4, par_el1
	tbnz x4, #0, .Lat_s1_fault
	cbnz x5, .Lat_s12_write
.Lat_s12_read_insn:
	at s12e1r, x2
	b .Lat_s12_result
.Lat_s12_write:
.Lat_s12_write_insn:
	at s12e1w, x2
.Lat_s12_result:
	isb
	mrs x1, par_el1
	tbnz x1, #0, .Lat_restore
	msr par_el1, x4
	mov w0, #NASSIST_COMPLETED
	ret
.Lat_s1_fault:
	tbz x6, #NRUN_NV_AT_TRANSLATION_FAULTS_BIT, .Lat_restore
	/* S/PTW, newer defined fault fields and reserved low fields must all
	 * be clear. Implementation-defined high fields are normalized away.
	 * A local translation failure performs no final data access, so there
	 * is no successful S1 output which needs an S2 ownership check. */
	ldr x0, =NATIVE_PAR_UNSUPPORTED_FAULT_FIELDS
	tst x4, x0
	b.ne .Lat_restore
	ubfx x0, x4, #1, #6
	and x0, x0, #0x3c
	cmp x0, #NATIVE_PAR_TRANSLATION_CLASS
	b.ne .Lat_restore
	and x4, x4, #0x7f
	orr x4, x4, #0x800
	msr par_el1, x4
	mov w0, #NASSIST_COMPLETED
	ret
.Lat_restore:
	msr par_el1, x3
.Lat_unhandled:
	mov w0, wzr
	ret
.Lat_expired:
	mov w0, #NASSIST_EXPIRED
	ret
.Lat_abort:
	msr par_el1, x3
	b hyp_vcpu_helper_abort
HYP_EXCEPTION_FIXUP(.Lat_s1_read_insn,.Lat_abort)
HYP_EXCEPTION_FIXUP(.Lat_s1_write_insn,.Lat_abort)
HYP_EXCEPTION_FIXUP(.Lat_s12_read_insn,.Lat_abort)
HYP_EXCEPTION_FIXUP(.Lat_s12_write_insn,.Lat_abort)
END_ASM_FUNC(hyp_vcpu_emulate_at)

.section .note.GNU-stack,"",@progbits
