/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Scoped, identity-mapped EL2 Stage-1 execution and coherent request transport. */

#include<asm.h>
#include<defines.h>
#include<errno.h>
#include<kernel/core/asm.h>
#include<hyp.h>
#include"hyp-scope.h"

#define SCOPE_SCTLR_M (1<<0)
#define SCOPE_SCTLR_C (1<<2)
#define SCOPE_SCTLR_I (1<<12)
#define SCOPE_SCTLR_WXN (1<<19)
#define SCOPE_HCR_VM (1<<0)
#define SCOPE_HCR_TGE (1<<27)
#define SCOPE_HCR_E2H_BIT 34

.section .hyp.text,"ax",@progbits

/* x1=identity VA, x2=length. Only x1-x4 and condition codes are clobbered. */
DECL_ASM_FUNC(hyp_scope_clean_range)
	cbz x2, .Lscope_clean_done
	dsb ishst
	mrs x3, ctr_el0
	ubfx x3, x3, #16, #4
	mov x4, #4
	lsl x3, x4, x3
	add x2, x1, x2
	sub x4, x3, #1
	bic x1, x1, x4
.Lscope_clean_next:
	dc civac, x1
	add x1, x1, x3
	cmp x1, x2
	b.lo .Lscope_clean_next
.Lscope_clean_done:
	ret
END_ASM_FUNC(hyp_scope_clean_range)

/* Trusted host args: root PA, TCR, mailbox PA, context PA, context size.
 * The immutable root always maps this code and every monitor stack at VA=PA.
 * No supplied EL1 VA is ever dereferenced by EL2.
 */
DECL_ASM_FUNC(hyp_proc_call_scoped)
	mrs x9, sctlr_el2
	tbnz x9, #0, .Lscope_busy
	mrs x1, hcr_el2
	tst x1, #SCOPE_HCR_VM
	b.ne .Lscope_busy
	tst x1, #SCOPE_HCR_TGE
	b.ne .Lscope_busy
	ldr x10, [x0, #HYP_CONTEXT_X(1)]
	ldr x11, [x0, #HYP_CONTEXT_X(2)]
	ldr x12, [x0, #HYP_CONTEXT_X(3)]
	ldr x13, [x0, #HYP_CONTEXT_X(4)]
	ldr x14, [x0, #HYP_CONTEXT_X(5)]
	tst x10, #(PAGE_SIZE-1)
	b.ne .Lscope_invalid
	tst x12, #(PAGE_SIZE-1)
	b.ne .Lscope_invalid
	tst x13, #(PAGE_SIZE-1)
	b.ne .Lscope_invalid
	tst x14, #(PAGE_SIZE-1)
	b.ne .Lscope_invalid
	mov x1, #HYP_SCOPE_CONTEXT_MAX
	cmp x14, x1
	b.hi .Lscope_invalid
	adds x1, x13, x14
	b.cs .Lscope_invalid
	/* Preserve all control state before activating the private translation. */
	add x8, x0, #HYP_CONTEXT_SIZE
	str x9, [x8, #HYP_SCOPE_SCTLR]
	mrs x1, tcr_el2
	mrs x2, ttbr0_el2
	stp x1, x2, [x8, #HYP_SCOPE_TCR]
	mrs x1, mair_el2
	mrs x2, par_el1
	stp x1, x2, [x8, #HYP_SCOPE_MAIR]
	str x12, [x8, #HYP_SCOPE_MAILBOX]
	stp x13, x14, [x8, #HYP_SCOPE_CONTEXT]
	/* Retire any clean EL1 alias of the bootstrap stack before changing its
	 * EL2 memory attributes. The mailbox is first read after WB is enabled. */
	mov x1, sp
	and x1, x1, #~(PAGE_SIZE-1)
	mov x2, #PAGE_SIZE
	bl hyp_scope_clean_range
	dsb sy
	msr ttbr0_el2, x10
	msr tcr_el2, x11
	mov x1, #0xff
	msr mair_el2, x1
	isb
	tlbi alle2
	dsb sy
	isb
	mov x1, #HYP_SCOPE_FLAG_ENTERED
	str x1, [x0, #HYP_CONTEXT_RESERVED]
	dsb sy
	orr x9, x9, #SCOPE_SCTLR_M
	orr x9, x9, #SCOPE_SCTLR_C
	orr x9, x9, #SCOPE_SCTLR_I
	orr x9, x9, #SCOPE_SCTLR_WXN
	msr sctlr_el2, x9
	isb
	/* The optional CPU state is bounded and must be wholly writable. */
	mov x5, x13
	mov x6, x14
.Lscope_context_next:
	cbz x6, .Lscope_context_done
	at s1e2r, x5
	isb
	mrs x1, par_el1
	tbnz x1, #0, .Lscope_context_fault
	at s1e2w, x5
	isb
	mrs x1, par_el1
	tbnz x1, #0, .Lscope_context_fault
	add x5, x5, #PAGE_SIZE
	sub x6, x6, #PAGE_SIZE
	b .Lscope_context_next
.Lscope_context_done:
	/* A complete command fits in one owned page; validate R and W before
	 * reading it or installing the result address into the exit path. */
	at s1e2r, x12
	isb
	mrs x1, par_el1
	tbnz x1, #0, .Lscope_fault
	at s1e2w, x12
	isb
	mrs x1, par_el1
	tbnz x1, #0, .Lscope_fault
	mov x1, #(HYP_SCOPE_FLAG_ENTERED|HYP_SCOPE_FLAG_MAILBOX)
	str x1, [x0, #HYP_CONTEXT_RESERVED]
	ldr x1, [x12, #HYP_CALL_DATA_REQ_ID]
	/* Only bounded, returning monitor operations are valid in this scope. */
	cmp x1, #HYP_CALL_ID_NOP
	b.eq .Lscope_dispatch
	cmp x1, #HYP_CALL_ID_INFO
	b.eq .Lscope_dispatch
	cmp x1, #HYP_CALL_ID_TLBI_ALL
	b.eq .Lscope_dispatch
	cmp x1, #HYP_CALL_ID_STAGE2_AT
	b.eq .Lscope_dispatch
	cmp x1, #HYP_CALL_ID_STAGE1_AT
	b.eq .Lscope_dispatch
	cmp x1, #HYP_CALL_ID_VCPU_RUN
	b.eq .Lscope_dispatch
	cmp x1, #HYP_CALL_ID_GUARDED_READ
	b.eq .Lscope_dispatch
	mov x1, #EPERM
	b .Lscope_error
.Lscope_dispatch:
	str x1, [x0, #HYP_CONTEXT_X(0)]
	ldp x1, x2, [x12, #HYP_CALL_DATA_REQ_ARG0]
	stp x1, x2, [x0, #HYP_CONTEXT_X(1)]
	ldp x1, x2, [x12, #HYP_CALL_DATA_REQ_ARG2]
	stp x1, x2, [x0, #HYP_CONTEXT_X(3)]
	ldp x1, x2, [x12, #HYP_CALL_DATA_REQ_ARG4]
	stp x1, x2, [x0, #HYP_CONTEXT_X(5)]
	ldp x1, x2, [x12, #HYP_CALL_DATA_REQ_ARG6]
	stp x1, x2, [x0, #HYP_CONTEXT_X(7)]
	b hyp_vector_dispatch
.Lscope_busy:
	mov x1, #EBUSY
	b .Lscope_error
.Lscope_invalid:
	mov x1, #EINVAL
	b .Lscope_error
.Lscope_context_fault:
	str xzr, [x8, #HYP_SCOPE_CONTEXT_SIZE]
.Lscope_fault:
	mov x1, #EFAULT
.Lscope_error:
	str x1, [x0, #HYP_CONTEXT_X(0)]
	stp xzr, xzr, [x0, #HYP_CONTEXT_X(1)]
	stp xzr, xzr, [x0, #HYP_CONTEXT_X(3)]
	b hyp_vector_exit
END_ASM_FUNC(hyp_proc_call_scoped)

/* Canonical frame is still at SP, with scope state above it. */
DECL_ASM_FUNC(hyp_scope_finish)
	mov x0, sp
	add x8, x0, #HYP_CONTEXT_SIZE
	ldr x16, [x8, #HYP_SCOPE_MAILBOX]
	ldr x1, [x0, #HYP_CONTEXT_RESERVED]
	tbz x1, #1, .Lscope_no_result
	ldr x1, [x0, #HYP_CONTEXT_X(0)]
	str x1, [x16, #HYP_CALL_DATA_RES_ERRNO]
	ldp x1, x2, [x0, #HYP_CONTEXT_X(1)]
	stp x1, x2, [x16, #HYP_CALL_DATA_RES_ARG0]
	ldp x1, x2, [x0, #HYP_CONTEXT_X(3)]
	stp x1, x2, [x16, #HYP_CALL_DATA_RES_ARG2]
	str xzr, [x0, #HYP_CONTEXT_X(0)]
.Lscope_no_result:
	stp xzr, xzr, [x0, #HYP_CONTEXT_X(1)]
	stp xzr, xzr, [x0, #HYP_CONTEXT_X(3)]
	str xzr, [x0, #HYP_CONTEXT_RESERVED]
	ldr x9, [x8, #HYP_SCOPE_SCTLR]
	ldp x10, x11, [x8, #HYP_SCOPE_TCR]
	ldp x12, x13, [x8, #HYP_SCOPE_MAIR]
	ldp x14, x15, [x8, #HYP_SCOPE_CONTEXT]
	/* Write back only owned writable ranges. The command page is valid only
	 * on a successful transport; a rejected foreign pointer is never used. */
	ldr x1, [x8, #HYP_SCOPE_MAILBOX]
	/* Probe again, since a bad-mailbox exit also uses this cleanup path. */
	at s1e2w, x1
	isb
	mrs x2, par_el1
	tbnz x2, #0, .Lscope_skip_mailbox
	mov x2, #PAGE_SIZE
	bl hyp_scope_clean_range
.Lscope_skip_mailbox:
	mov x1, x14
	mov x2, x15
	bl hyp_scope_clean_range
	mov x1, sp
	and x1, x1, #~(PAGE_SIZE-1)
	mov x2, #PAGE_SIZE
	bl hyp_scope_clean_range
	dsb sy
	msr sctlr_el2, x9
	isb
	tlbi alle2
	dsb sy
	isb
	msr ttbr0_el2, x11
	msr tcr_el2, x10
	msr mair_el2, x12
	msr par_el1, x13
	isb
	b hyp_vector_exit
END_ASM_FUNC(hyp_scope_finish)

DECL_ASM_FUNC(hyp_proc_call_stage1_at)
	mrs x1, sctlr_el2
	tbz x1, #0, .Lscope_at_unavailable
	mrs x9, par_el1
	ldr x2, [x0, #HYP_CONTEXT_X(1)]
	ldr x3, [x0, #HYP_CONTEXT_X(2)]
	cbz x3, .Lscope_at_read
	at s1e2w, x2
	b .Lscope_at_done
.Lscope_at_read:
	at s1e2r, x2
.Lscope_at_done:
	isb
	mrs x1, par_el1
	msr par_el1, x9
	str xzr, [x0, #HYP_CONTEXT_X(0)]
	str x1, [x0, #HYP_CONTEXT_X(1)]
	stp xzr, xzr, [x0, #HYP_CONTEXT_X(2)]
	str xzr, [x0, #HYP_CONTEXT_X(4)]
	b hyp_vector_exit
.Lscope_at_unavailable:
	mov x1, #ENOTSUP
	b .Lscope_error
END_ASM_FUNC(hyp_proc_call_stage1_at)

/* An unexpected monitor exception is fatal, but must not enter ordinary
 * kernel code/data while a restricted translation regime is still active. */
DECL_ASM_FUNC(hyp_scope_fatal_disable)
	mrs x9, sctlr_el2
	tbz x9, #0, .Lscope_fatal_done
	mov x17, x30
	adrp x1, _hyp_data_start
	add x1, x1, #:lo12:_hyp_data_start
	adrp x2, _hyp_data_end
	add x2, x2, #:lo12:_hyp_data_end
	sub x2, x2, x1
	bl hyp_scope_clean_range
	dsb sy
	bic x9, x9, #SCOPE_SCTLR_M
	bic x9, x9, #SCOPE_SCTLR_C
	bic x9, x9, #SCOPE_SCTLR_I
	msr sctlr_el2, x9
	isb
	mov x30, x17
.Lscope_fatal_done:
	ret
END_ASM_FUNC(hyp_scope_fatal_disable)
