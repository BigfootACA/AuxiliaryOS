/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 EL2 monitor vectors and call processing
 *
 */

#include<asm.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>
#include<hyp.h>
#include"hyp-scope.h"
#include"hyp-vcpu.h"

#define HYP_ESR_EC_SHIFT         26
#define HYP_ESR_EC_HVC64         0x16
#define HYP_ESR_ISS_MASK         0xFFFF

.section .hyp.bss,"aw",@nobits
.balign 64
DECL_ASM_SPACE(hyp_last_context,HYP_CONTEXT_SIZE)
.balign 64
DECL_ASM_VAR64(hyp_last_sequence,0)

.section .hyp.text,"ax",@progbits

#define EXC_ENTRY(_name,_type) \
	.balign 0x80; \
	DECL_ASM_FUNC(hyp_hand_##_name); \
	stp x0, x1, [sp, #-0x10]!; \
	msr daifset, #DAIF_WR_ALL; \
	mov x0, ##_type; \
	b hyp_vector_entry; \
	END_ASM_FUNC(hyp_hand_##_name)

/* VBAR_EL2 requires a 2 KiB aligned, 2 KiB vector table. */
.balign 0x800
hyp_vector_table:
	.globl hyp_vector_table
	.type hyp_vector_table, %object
EXC_ENTRY(sync_sp0,AARCH64_EXC_SYNC_SP0)
EXC_ENTRY(irq_sp0,AARCH64_EXC_IRQ_SP0)
EXC_ENTRY(fiq_sp0,AARCH64_EXC_FIQ_SP0)
EXC_ENTRY(serr_sp0,AARCH64_EXC_SERR_SP0)
EXC_ENTRY(sync_spx,AARCH64_EXC_SYNC_SPX)
EXC_ENTRY(irq_spx,AARCH64_EXC_IRQ_SPX)
EXC_ENTRY(fiq_spx,AARCH64_EXC_FIQ_SPX)
EXC_ENTRY(serr_spx,AARCH64_EXC_SERR_SPX)
EXC_ENTRY(sync_aarch64,AARCH64_EXC_SYNC_AARCH64)
EXC_ENTRY(irq_aarch64,AARCH64_EXC_IRQ_AARCH64)
EXC_ENTRY(fiq_aarch64,AARCH64_EXC_FIQ_AARCH64)
EXC_ENTRY(serr_aarch64,AARCH64_EXC_SERR_AARCH64)
EXC_ENTRY(sync_aarch32,AARCH64_EXC_SYNC_AARCH32)
EXC_ENTRY(irq_aarch32,AARCH64_EXC_IRQ_AARCH32)
EXC_ENTRY(fiq_aarch32,AARCH64_EXC_FIQ_AARCH32)
EXC_ENTRY(serr_aarch32,AARCH64_EXC_SERR_AARCH32)
.balign 0x800
DECL_ASM_END(hyp_vector_table)

/*
 * Build a complete integer and EL2 syndrome frame. The first x0/x1 pair was
 * saved by the 128-byte vector slot so that the common path can use x0 for
 * the vector type without losing any host state.
 */
DECL_ASM_FUNC(hyp_vector_entry)
	sub sp, sp, #(HYP_CONTEXT_SIZE+HYP_SCOPE_SAVE_SIZE)
	str x0, [sp, #HYP_CONTEXT_TYPE]
	stp x2,  x3,  [sp, #HYP_CONTEXT_X(2)]
	stp x4,  x5,  [sp, #HYP_CONTEXT_X(4)]
	stp x6,  x7,  [sp, #HYP_CONTEXT_X(6)]
	stp x8,  x9,  [sp, #HYP_CONTEXT_X(8)]
	stp x10, x11, [sp, #HYP_CONTEXT_X(10)]
	stp x12, x13, [sp, #HYP_CONTEXT_X(12)]
	stp x14, x15, [sp, #HYP_CONTEXT_X(14)]
	stp x16, x17, [sp, #HYP_CONTEXT_X(16)]
	stp x18, x19, [sp, #HYP_CONTEXT_X(18)]
	stp x20, x21, [sp, #HYP_CONTEXT_X(20)]
	stp x22, x23, [sp, #HYP_CONTEXT_X(22)]
	stp x24, x25, [sp, #HYP_CONTEXT_X(24)]
	stp x26, x27, [sp, #HYP_CONTEXT_X(26)]
	stp x28, x29, [sp, #HYP_CONTEXT_X(28)]
	str x30, [sp, #HYP_CONTEXT_X(30)]

	/* Copy the pair saved by the vector slot into its canonical offsets. */
	ldp x2, x3, [sp, #(HYP_CONTEXT_SIZE+HYP_SCOPE_SAVE_SIZE)]
	stp x2, x3, [sp, #HYP_CONTEXT_X(0)]

	ldr x0, [sp, #HYP_CONTEXT_TYPE]
	and x1, x0, #AARCH64_EXC_EL_MASK
	cmp x1, #AARCH64_EXC_EL_CUR
	b.ne .Lhyp_lower_sp
	add x2, sp, #HYP_VECTOR_FRAME_SIZE
	b .Lhyp_sp_saved
.Lhyp_lower_sp:
	mrs x2, sp_el1
.Lhyp_sp_saved:
	str x2, [sp, #HYP_CONTEXT_SP]
	mrs x2, elr_el2
	mrs x3, spsr_el2
	stp x2, x3, [sp, #HYP_CONTEXT_ELR]
	mrs x2, esr_el2
	mrs x3, far_el2
	stp x2, x3, [sp, #HYP_CONTEXT_ESR]
	mrs x2, hpfar_el2
	mrs x3, hcr_el2
	stp x2, x3, [sp, #HYP_CONTEXT_HPFAR]
	mrs x2, vttbr_el2
	mrs x3, mpidr_el1
	stp x2, x3, [sp, #HYP_CONTEXT_VTTBR]
	str xzr, [sp, #HYP_CONTEXT_RESERVED]

	mov x0, sp
	b hyp_vector_dispatch
END_ASM_FUNC(hyp_vector_entry)

/* x0 = hyp_context*. Only our private HVC immediate enters the call table. */
DECL_ASM_FUNC(hyp_vector_dispatch)
	/* A synchronous fault inside the monitor has a nested current-EL
	 * frame. Recover it before consulting guest-active state; never pass
	 * that frame to the lower-EL native exit's scope-layout decoder. */
	ldr x1, [x0, #HYP_CONTEXT_TYPE]
	and x1, x1, #AARCH64_EXC_EL_MASK
	mov x2, #AARCH64_EXC_EL_CUR
	cmp x1, x2
	b.ne .Lhyp_from_lower
	bl hyp_exception_fixup
	cbnz w0, hyp_vector_exit
	mov x0, sp
	b .Lhyp_unexpected
.Lhyp_from_lower:
	/* A guest's private HVC immediate is still a guest exit, never a host
	 * service request. Test this before decoding any call ID or syndrome. */
	mrs x1, tpidr_el2
	tbnz x1, #NATIVE_VCPU_GUEST_ACTIVE_BIT, hyp_vcpu_trap
	ldr x1, [x0, #HYP_CONTEXT_TYPE]
	mov x2, #AARCH64_EXC_SYNC_AARCH64
	cmp x1, x2
	b.ne .Lhyp_unexpected
	ldr x1, [x0, #HYP_CONTEXT_ESR]
	ubfx x2, x1, #HYP_ESR_EC_SHIFT, #6
	cmp x2, #HYP_ESR_EC_HVC64
	b.ne .Lhyp_unexpected
	and x2, x1, #HYP_ESR_ISS_MASK
	mov x3, #HYP_HVC_IMM
	cmp x2, x3
	b.ne .Lhyp_foreign_hvc

	ldr x1, [x0, #HYP_CONTEXT_X(0)]
	cmp x1, #HYP_CALL_ID_LAST
	b.hs .Lhyp_invalid_call
	adr x2, hyp_call_table
	add x2, x2, x1, lsl #2
	br x2

.Lhyp_foreign_hvc:
	mov x1, #-1
	str x1, [x0, #HYP_CONTEXT_X(0)]
	b hyp_vector_exit

.Lhyp_invalid_call:
	mov x1, #ENOSYS
	str x1, [x0, #HYP_CONTEXT_X(0)]
	stp xzr, xzr, [x0, #HYP_CONTEXT_X(1)]
	stp xzr, xzr, [x0, #HYP_CONTEXT_X(3)]
	b hyp_vector_exit

.Lhyp_unexpected:
	bl hyp_publish_trap
	bl hyp_scope_fatal_disable
	set_boot_status(BOOT_STATUS_BAD_EXCEPTION)
	b cpu_freeze
END_ASM_FUNC(hyp_vector_dispatch)

.balign 16
hyp_call_table:
	.globl hyp_call_table
	.type hyp_call_table, %object
	b hyp_proc_call_nop
	b hyp_proc_call_jump
	b hyp_proc_call_jump_light
	b hyp_proc_call_info
	b hyp_proc_call_tlbi_all
	b hyp_proc_call_stage2_at
	b hyp_proc_call_scoped
	b hyp_proc_call_stage1_at
	b hyp_proc_call_tlbi_vmid
	b hyp_proc_call_vcpu_run
	b hyp_proc_call_timer_ack
	b hyp_proc_call_guarded_read
DECL_ASM_END(hyp_call_table)

/* x0 = hyp_context*. */
DECL_ASM_FUNC(hyp_proc_call_nop)
	str xzr, [x0, #HYP_CONTEXT_X(0)]
	stp xzr, xzr, [x0, #HYP_CONTEXT_X(1)]
	stp xzr, xzr, [x0, #HYP_CONTEXT_X(3)]
	b hyp_vector_exit
END_ASM_FUNC(hyp_proc_call_nop)

DECL_ASM_FUNC(hyp_proc_call_info)
	str xzr, [x0, #HYP_CONTEXT_X(0)]
	mov x1, #HYP_ABI_VERSION
	movz x2, #(HYP_FEATURES&0xffff)
	movk x2, #((HYP_FEATURES>>16)&0xffff),lsl #16
	mrs x3, id_aa64pfr0_el1
	ubfx x3, x3, #24, #4
	cbz x3, .Lhyp_info_no_gic
	mrs x3, ICC_SRE_EL2
	tbz x3, #0, .Lhyp_info_no_gic
	orr x2, x2, #HYP_FEATURE_GIC_TRAPS
.Lhyp_info_no_gic:
	mrs x3, hcr_el2
	mrs x4, sctlr_el2
	stp x1, x2, [x0, #HYP_CONTEXT_X(1)]
	stp x3, x4, [x0, #HYP_CONTEXT_X(3)]
	b hyp_vector_exit
END_ASM_FUNC(hyp_proc_call_info)

DECL_ASM_FUNC(hyp_proc_call_tlbi_all)
	dsb ishst
	tlbi alle2is
	tlbi vmalls12e1is
	dsb ish
	isb
	b hyp_proc_call_nop
END_ASM_FUNC(hyp_proc_call_tlbi_all)

/*
 * A valid jump never returns. arg0 is the physical target, arg1-arg6 are
 * x0-x5. The caller must make the physical payload coherent before entry.
 */
DECL_ASM_FUNC(hyp_proc_call_jump_light)
	ldr x7, [x0, #HYP_CONTEXT_X(1)]
	cbz x7, .Lhyp_bad_jump
	tst x7, #3
	b.ne .Lhyp_bad_jump
	ldr x6, =PHY_ADDR_MAX
	cmp x7, x6
	b.hi .Lhyp_bad_jump
	mov x9, x0
	add sp, x9, #HYP_VECTOR_FRAME_SIZE
	ldp x0, x1, [x9, #HYP_CONTEXT_X(2)]
	ldp x2, x3, [x9, #HYP_CONTEXT_X(4)]
	ldp x4, x5, [x9, #HYP_CONTEXT_X(6)]
	br x7
.Lhyp_bad_jump:
	mov x1, #EINVAL
	str x1, [x0, #HYP_CONTEXT_X(0)]
	stp xzr, xzr, [x0, #HYP_CONTEXT_X(1)]
	stp xzr, xzr, [x0, #HYP_CONTEXT_X(3)]
	b hyp_vector_exit
END_ASM_FUNC(hyp_proc_call_jump_light)

DECL_ASM_FUNC(hyp_proc_call_jump)
	/* Validate before changing the suspended EL1 host translation regime. */
	ldr x7, [x0, #HYP_CONTEXT_X(1)]
	cbz x7, .Lhyp_bad_jump
	tst x7, #3
	b.ne .Lhyp_bad_jump
	ldr x6, =PHY_ADDR_MAX
	cmp x7, x6
	b.hi .Lhyp_bad_jump
	/* Linux INIT_SCTLR_EL1_MMU_OFF, preserving architectural RES1 bits. */
	movz x1, #0x0800
	movk x1, #0x3050, lsl #16
	mrs x2, hcr_el2
	tbnz x2, #34, .Lhyp_jump_sctlr_el12
	msr sctlr_el1, x1
	b .Lhyp_jump_sctlr_done
.Lhyp_jump_sctlr_el12:
	msr S3_5_C1_C0_0, x1            /* SCTLR_EL12 */
.Lhyp_jump_sctlr_done:
	/* Linux INIT_SCTLR_EL2_MMU_OFF for the monitor itself. */
	movz x1, #0x0830
	movk x1, #0x30c5, lsl #16
	msr sctlr_el2, x1
	isb
	dsb sy
	tlbi alle2
	tlbi vmalle1
	tlbi vmalls12e1
	dsb sy
	isb
	b hyp_proc_call_jump_light
END_ASM_FUNC(hyp_proc_call_jump)

/*
 * Copy a fatal EL2 frame to debugger-visible storage. Odd sequence values
 * serialize writers and mark an update in progress; an even value publishes a
 * complete frame after all context cache lines have reached the point of
 * coherency.
 */
DECL_ASM_FUNC(hyp_publish_trap)
	mov x5, x0
	adrp x6, hyp_last_sequence
	add x6, x6, #:lo12:hyp_last_sequence
.Lhyp_publish_lock:
	ldaxr x7, [x6]
	tbnz x7, #0, .Lhyp_publish_wait
	add x8, x7, #1
	stlxr w9, x8, [x6]
	cbnz w9, .Lhyp_publish_lock
	dc cvac, x6
	dsb sy
	b .Lhyp_publish_locked
.Lhyp_publish_wait:
	clrex
	yield
	b .Lhyp_publish_lock
.Lhyp_publish_locked:
	adrp x1, hyp_last_context
	add x1, x1, #:lo12:hyp_last_context
	mov x2, #HYP_CONTEXT_SIZE
.Lhyp_copy_trap:
	ldp x3, x4, [x5], #0x10
	stp x3, x4, [x1]
	dc cvac, x1
	add x1, x1, #0x10
	subs x2, x2, #0x10
	b.ne .Lhyp_copy_trap
	/* Publish only after every context line is globally observable. */
	dsb sy
	add x7, x7, #2
	stlr x7, [x6]
	dc cvac, x6
	dsb sy
	ret
END_ASM_FUNC(hyp_publish_trap)

DECL_ASM_FUNC(hyp_vector_exit)
	ldr x1, [sp, #HYP_CONTEXT_RESERVED]
	cbnz x1, hyp_scope_finish
	ldr x1, [sp, #HYP_CONTEXT_ELR]
	msr elr_el2, x1
	ldr x1, [sp, #HYP_CONTEXT_SPSR]
	msr spsr_el2, x1
	ldp x2,  x3,  [sp, #HYP_CONTEXT_X(2)]
	ldp x4,  x5,  [sp, #HYP_CONTEXT_X(4)]
	ldp x6,  x7,  [sp, #HYP_CONTEXT_X(6)]
	ldp x8,  x9,  [sp, #HYP_CONTEXT_X(8)]
	ldp x10, x11, [sp, #HYP_CONTEXT_X(10)]
	ldp x12, x13, [sp, #HYP_CONTEXT_X(12)]
	ldp x14, x15, [sp, #HYP_CONTEXT_X(14)]
	ldp x16, x17, [sp, #HYP_CONTEXT_X(16)]
	ldp x18, x19, [sp, #HYP_CONTEXT_X(18)]
	ldp x20, x21, [sp, #HYP_CONTEXT_X(20)]
	ldp x22, x23, [sp, #HYP_CONTEXT_X(22)]
	ldp x24, x25, [sp, #HYP_CONTEXT_X(24)]
	ldp x26, x27, [sp, #HYP_CONTEXT_X(26)]
	ldp x28, x29, [sp, #HYP_CONTEXT_X(28)]
	ldr x30, [sp, #HYP_CONTEXT_X(30)]
	ldp x0, x1, [sp, #HYP_CONTEXT_X(0)]
	add sp, sp, #HYP_VECTOR_FRAME_SIZE
	eret
END_ASM_FUNC(hyp_vector_exit)
