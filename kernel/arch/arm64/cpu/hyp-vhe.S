/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Enter a private identity map without carrying host translations into it. */

#include<asm.h>
#include<defines.h>
#include<kernel/core/asm.h>
#include<hyp.h>
#include"hyp-scope.h"

.arch armv8.1-a

#define VHE_SAVE_SIZE 0x80

.section .hyp.text,"ax",@progbits

/* x0=request, x1=stack VA, x2=stack PA. The caller masks all exceptions. */
DECL_ASM_FUNC(hyp_vhe_scoped)
	stp x19, x20, [sp, #-0x60]!
	stp x21, x22, [sp, #0x10]
	stp x23, x24, [sp, #0x20]
	stp x25, x26, [sp, #0x30]
	stp x27, x28, [sp, #0x40]
	stp x29, x30, [sp, #0x50]
	sub x1, x1, #VHE_SAVE_SIZE
	sub x2, x2, #VHE_SAVE_SIZE
	mov x9, sp
	mrs x10, vbar_el2
	stp x9, x10, [x1]
	mrs x9, tcr_el2
	mrs x10, ttbr0_el2
	stp x9, x10, [x1, #0x10]
	mrs x9, ttbr1_el2
	mrs x10, mair_el2
	stp x9, x10, [x1, #0x20]
	mrs x9, sctlr_el2
	mrs x10, hcr_el2
	stp x9, x10, [x1, #0x30]
	mrs x9, elr_el2
	mrs x10, spsr_el2
	stp x9, x10, [x1, #0x40]
	mrs x9, tpidr_el2
	mrs x10, par_el1
	stp x9, x10, [x1, #0x50]
	adr x9, .Lvhe_host_return
	stp x9, x0, [x1, #0x60]
	str x18, [x1, #0x70]
	dsb ishst
	mrs x9, ctr_el0
	ubfx x9, x9, #16, #4
	mov x10, #4
	lsl x9, x10, x9
	mov x10, x1
.Lvhe_clean_record:
	dc cvac, x10
	add x10, x10, x9
	add x11, x1, #VHE_SAVE_SIZE
	cmp x10, x11
	b.lo .Lvhe_clean_record
	dsb sy
	/* Preserve the high host mapping only during the low-alias transition. */
	ldr x9, [x0, #HYP_CALL_DATA_REQ_ARG0]
	ldr x10, [x0, #HYP_CALL_DATA_REQ_ARG1]
	mrs x11, tcr_el2
	bfi x11, x10, #0, #16
	dsb ishst
	msr ttbr0_el2, x9
	msr tcr_el2, x11
	isb
	tlbi alle2
	dsb ish
	isb
	/* All following addresses are physical, including the saved frame. */
	sub x18, x1, x2
	adr x17, .Lvhe_physical
	sub x17, x17, x18
	ldp x3, x4, [x0, #HYP_CALL_DATA_REQ_ARG0]
	ldp x5, x6, [x0, #HYP_CALL_DATA_REQ_ARG2]
	ldr x7, [x0, #HYP_CALL_DATA_REQ_ARG4]
	br x17
.Lvhe_physical:
	mov sp, x2
	mrs x9, sctlr_el2
	bic x9, x9, #1
	bic x9, x9, #4
	bic x9, x9, #(1<<12)
	msr sctlr_el2, x9
	isb
	msr ttbr1_el2, xzr
	msr tcr_el2, x4
	mrs x9, hcr_el2
	bic x9, x9, #(1<<27)
	msr hcr_el2, x9
	msr tpidr_el2, xzr
	adrp x9, hyp_vector_table
	add x9, x9, #:lo12:hyp_vector_table
	msr vbar_el2, x9
	isb
	sub sp, sp, #HYP_VECTOR_FRAME_SIZE
	/* Build the same trusted host-call frame as the nVHE HVC gate. */
	mov x9, sp
	mov x10, #(HYP_VECTOR_FRAME_SIZE/16)
.Lvhe_zero_frame:
	stp xzr, xzr, [x9], #16
	subs x10, x10, #1
	b.ne .Lvhe_zero_frame
	mov x9, #HYP_CALL_ID_SCOPED
	str x9, [sp, #HYP_CONTEXT_X(0)]
	stp x3, x4, [sp, #HYP_CONTEXT_X(1)]
	stp x5, x6, [sp, #HYP_CONTEXT_X(3)]
	str x7, [sp, #HYP_CONTEXT_X(5)]
	adr x9, .Lvhe_return
	str x9, [sp, #HYP_CONTEXT_ELR]
	mov x9, #0x3c9
	str x9, [sp, #HYP_CONTEXT_SPSR]
	mov x9, #AARCH64_EXC_SYNC_AARCH64
	str x9, [sp, #HYP_CONTEXT_TYPE]
	ldr x9, =((0x16<<26)|HYP_HVC_IMM)
	str x9, [sp, #HYP_CONTEXT_ESR]
	mov x0, sp
	b hyp_proc_call_scoped
.Lvhe_return:
	/* Scope finish left the monitor MMU off; restore the host while at PA. */
	ldp x9, x10, [sp, #0x40]
	msr elr_el2, x9
	msr spsr_el2, x10
	ldp x9, x10, [sp, #0x50]
	msr tpidr_el2, x9
	msr par_el1, x10
	ldp x9, x10, [sp, #0x20]
	msr ttbr1_el2, x9
	msr mair_el2, x10
	ldp x14, x15, [sp, #0x10]
	mov x9, x14
	mrs x10, tcr_el2
	bfi x9, x10, #0, #16
	msr tcr_el2, x9
	ldp x9, x10, [sp, #0x30]
	msr hcr_el2, x10
	ldr x16, [sp, #0x08]
	ldr x17, [sp, #0x60]
	ldr x18, [sp]
	ldr x13, [sp, #0x70]
	dsb sy
	tlbi alle2
	dsb sy
	isb
	msr sctlr_el2, x9
	isb
	br x17
.Lvhe_host_return:
	msr ttbr0_el2, x15
	msr tcr_el2, x14
	msr vbar_el2, x16
	isb
	tlbi alle2
	dsb sy
	isb
	mov sp, x18
	mov x18, x13
	ldp x21, x22, [sp, #0x10]
	ldp x23, x24, [sp, #0x20]
	ldp x25, x26, [sp, #0x30]
	ldp x27, x28, [sp, #0x40]
	ldp x29, x30, [sp, #0x50]
	ldp x19, x20, [sp], #0x60
	ret
END_ASM_FUNC(hyp_vhe_scoped)
