/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<kernel/core/asm.h>
#include"handoff-private.h"
#include"psci-entry-private.h"
#include<cache-ops.h>
#include<hyp.h>

.section .text,"ax",@progbits
.balign 16

/* x0 = physical root, x1 = physical code, x2 = physical control record.
 * No stack access or return after replacing the former TTBR0. */
DECL_ASM_FUNC(kexec_arm64_install)
	msr daifset, #15
	msr cntv_ctl_el0, xzr
	msr cntp_ctl_el0, xzr
	dsb sy
	msr ttbr0_el1, xzr
	isb
	tlbi vmalle1
	dsb sy
	msr ttbr0_el1, x0
	mrs x3, tcr_el1
	bic x3, x3, #(1<<7) /* enable TTBR0 walks */
	bic x3, x3, #(1<<22) /* select TTBR0 ASID */
	msr tcr_el1, x3
	ic iallu
	dsb sy
	isb
	mov x0, x2
	br x1
END_ASM_FUNC(kexec_arm64_install)

.balign 16
DECL_ASM_FUNC(kexec_arm64_trampoline_start)
	mov x19, x0
	/* Stop cache allocation first; clean/invalidate by set/way before turning
	 * off translations. All code below is position independent and retained. */
	arm64_stop_data_cache
	ic iallu
	dsb sy
	isb
	movz x1, #(KEXEC_ARM64_SCTLR_MMU_OFF&0xffff)
	movk x1, #(KEXEC_ARM64_SCTLR_MMU_OFF>>16), lsl #16
	msr sctlr_el1, x1
	isb
	tlbi vmalle1
	dsb sy
	isb
	adr x1, kexec_arm64_trampoline_start
	add x2, x1, #KEXEC_ARM64_VECTOR_OFFSET
	msr vbar_el1, x2
	add x1, x1, #KEXEC_ARM64_MEMORY_SIZE
	mov sp, x1
	isb
	/* Move into the retained EL2 island before overwriting any old kernel
	 * destinations: those destinations may include the former monitor. */
	ldr w1, [x19, #KEXEC_ARM64_LEVEL_OFFSET]
	cmp w1, #KEXEC_ARM64_EL2
	b.eq .Ljump_el2
	ldr x1, [x19, #KEXEC_ARM64_PSCI_OFFSET]
	cbz x1, .Lmoves_begin
.Ljump_el2:
	mov x0, #HYP_CALL_ID_JUMP
	adr x1, .Lphysical_el2
	mov x2, x19
	mov x3, xzr
	mov x4, xzr
	mov x5, xzr
	mov x6, xzr
	mov x7, xzr
	mov x8, xzr
	hvc #HYP_HVC_IMM
.Lhandoff_failed:
	wfe
	b .Lhandoff_failed

.Lphysical_el2:
	mov x19, x0
	msr daifset, #15
	msr spsel, #1
	adr x1, kexec_arm64_trampoline_start
	add x2, x1, #KEXEC_ARM64_VECTOR_OFFSET
	msr vbar_el2, x2
	add x1, x1, #KEXEC_ARM64_MEMORY_SIZE
	mov sp, x1
	/* Revoke the old VM and monitor routing before accepting any target
	 * memory. No old stack, vector or Stage-2 root survives this point. */
	mov x1, #KEXEC_ARM64_HCR_RW
	msr hcr_el2, x1
	isb
	msr vttbr_el2, xzr
	msr vtcr_el2, xzr
	msr tpidr_el2, xzr
	msr hstr_el2, xzr
	msr cnthp_ctl_el2, xzr
	msr cntvoff_el2, xzr
	mov x1, #3
	msr cnthctl_el2, x1
	mrs x1, cptr_el2
	bic x1, x1, #KEXEC_ARM64_CPTR_TFP
	msr cptr_el2, x1
	dsb sy
	tlbi alle2
	tlbi alle1
	dsb sy
	ic iallu
	isb
	ldr x0, [x19, #KEXEC_ARM64_PSCI_OFFSET]
	cbz x0, .Lmoves_begin
	ldr x1, [x0, #KEXEC_PSCI_SLOT_HEADER]
	ldr x1, [x1, #KEXEC_PSCI_HEADER_INSTALL]
	blr x1

.Lmoves_begin:
	ldr x20, [x19, #KEXEC_ARM64_MOVE_COUNT_OFFSET]
	add x21, x19, #KEXEC_ARM64_MOVES_OFFSET
.Lmove:
	cbz x20, .Lrestore
	ldp x1, x2, [x21]
	ldr x3, [x21, #16]
	cmp x1, x2
	b.eq .Lmove_next
	b.hi .Lcopy_forward
	add x4, x1, x3
	cmp x2, x4
	b.hs .Lcopy_forward
	/* memmove backwards for overlap within this segment. */
	add x1, x1, x3
	add x2, x2, x3
.Lcopy_backward:
	cbz x3, .Lmove_next
	ldrb w4, [x1, #-1]!
	strb w4, [x2, #-1]!
	sub x3, x3, #1
	b .Lcopy_backward
.Lcopy_forward:
	cmp x3, #16
	b.lo .Lcopy_tail
	ldp x4, x5, [x1], #16
	stp x4, x5, [x2], #16
	sub x3, x3, #16
	b .Lcopy_forward
.Lcopy_tail:
	cbz x3, .Lmove_next
	ldrb w4, [x1], #1
	strb w4, [x2], #1
	sub x3, x3, #1
	b .Lcopy_tail
.Lmove_next:
	add x21, x21, #KEXEC_ARM64_MOVE_SIZE
	sub x20, x20, #1
	b .Lmove

.Lrestore:
	ldr w1, [x19, #KEXEC_ARM64_LEVEL_OFFSET]
	cmp w1, #KEXEC_ARM64_EL2
	b.eq .Lrestore_el2
	ldrb w1, [x19, #KEXEC_ARM64_MMU_APPLY_OFFSET]
	cbz w1, .Ltranslation_ready
	/* Pending guest registers replace the former host only after CPU/DMA/IRQ
	 * retirement and physical moves. The MMU remains off while restoring. */
	ldr x1, [x19, #KEXEC_ARM64_MMU_TTBR0_OFFSET]
	msr ttbr0_el1, x1
	ldr x1, [x19, #KEXEC_ARM64_MMU_TTBR1_OFFSET]
	msr ttbr1_el1, x1
	ldr x1, [x19, #KEXEC_ARM64_MMU_TCR_OFFSET]
	msr tcr_el1, x1
	ldr x1, [x19, #KEXEC_ARM64_MMU_MAIR_OFFSET]
	msr mair_el1, x1
	ldr x1, [x19, #KEXEC_ARM64_MMU_VBAR_OFFSET]
	cbz x1, .Ltranslation_ready
	msr vbar_el1, x1
.Ltranslation_ready:
	isb
	tlbi vmalle1
	dsb sy
	ic iallu
	dsb sy
	isb
	ldr x1, [x19, #KEXEC_ARM64_PSCI_OFFSET]
	cbnz x1, .Lreturn_el1_from_el2
	ldr x1, [x19, #KEXEC_ARM64_PC_OFFSET]
	msr elr_el1, x1
	ldr x1, [x19, #KEXEC_ARM64_NZCV_OFFSET]
	mov x2, #KEXEC_ARM64_SPSR_EL1H
	orr x1, x1, x2
	msr spsr_el1, x1
	b .Ltarget_stack

.Lreturn_el1_from_el2:
	ldr x1, [x19, #KEXEC_ARM64_PC_OFFSET]
	msr elr_el2, x1
	ldr x1, [x19, #KEXEC_ARM64_NZCV_OFFSET]
	mov x2, #KEXEC_ARM64_SPSR_EL1H
	orr x1, x1, x2
	msr spsr_el2, x1
	ldr x1, [x19, #KEXEC_ARM64_SP_OFFSET]
	cbz x1, .Lstack_ready
	msr sp_el1, x1
	b .Lstack_ready

.Lrestore_el2:
	ldrb w1, [x19, #KEXEC_ARM64_MMU_APPLY_OFFSET]
	cbz w1, .Lel1_bank_ready
	/* Preserve the caller's EL1 bank before E2H can select EL12 aliases. */
	ldr x1, [x19, #KEXEC_ARM64_MMU_TTBR0_OFFSET]
	msr ttbr0_el1, x1
	ldr x1, [x19, #KEXEC_ARM64_MMU_TTBR1_OFFSET]
	msr ttbr1_el1, x1
	ldr x1, [x19, #KEXEC_ARM64_MMU_TCR_OFFSET]
	msr tcr_el1, x1
	ldr x1, [x19, #KEXEC_ARM64_MMU_MAIR_OFFSET]
	msr mair_el1, x1
	ldr x1, [x19, #KEXEC_ARM64_MMU_VBAR_OFFSET]
	msr vbar_el1, x1
	ldr x1, [x19, #KEXEC_ARM64_MMU_SCTLR_OFFSET]
	msr sctlr_el1, x1
.Lel1_bank_ready:
	ldr x1, [x19, #KEXEC_ARM64_EL2_HCR_OFFSET]
	msr hcr_el2, x1
	isb
	tbz x1, #34, .Lel2_nonvhe
	mov x2, #KEXEC_ARM64_CPTR_FPEN
	msr cptr_el2, x2
	mov x2, #(3<<10)
	msr cnthctl_el2, x2
	ldr x2, [x19, #KEXEC_ARM64_EL2_TTBR1_OFFSET]
	msr S3_4_C2_C0_1, x2 /* TTBR1_EL2, available with VHE. */
.Lel2_nonvhe:
	ldr x2, [x19, #KEXEC_ARM64_EL2_VBAR_OFFSET]
	msr vbar_el2, x2
	ldr x1, [x19, #KEXEC_ARM64_EL2_TTBR0_OFFSET]
	msr ttbr0_el2, x1
	ldr x1, [x19, #KEXEC_ARM64_EL2_TCR_OFFSET]
	msr tcr_el2, x1
	ldr x1, [x19, #KEXEC_ARM64_EL2_MAIR_OFFSET]
	msr mair_el2, x1
	isb
	tlbi alle2
	dsb sy
	ic iallu
	isb
	ldr x1, [x19, #KEXEC_ARM64_PC_OFFSET]
	msr elr_el2, x1
	ldr x1, [x19, #KEXEC_ARM64_NZCV_OFFSET]
	mov x2, #KEXEC_ARM64_SPSR_EL2H
	orr x1, x1, x2
	msr spsr_el2, x1
.Ltarget_stack:
	ldr x1, [x19, #KEXEC_ARM64_SP_OFFSET]
	cbz x1, .Lstack_ready
	mov sp, x1
.Lstack_ready:
	ldr w1, [x19, #KEXEC_ARM64_FPSR_OFFSET]
	msr fpsr, x1
	ldr w1, [x19, #KEXEC_ARM64_FPCR_OFFSET]
	msr fpcr, x1
	add x18, x19, #KEXEC_ARM64_Q_OFFSET(0)
	ldp q0, q1, [x18], #32
	ldp q2, q3, [x18], #32
	ldp q4, q5, [x18], #32
	ldp q6, q7, [x18], #32
	ldp q8, q9, [x18], #32
	ldp q10, q11, [x18], #32
	ldp q12, q13, [x18], #32
	ldp q14, q15, [x18], #32
	ldp q16, q17, [x18], #32
	ldp q18, q19, [x18], #32
	ldp q20, q21, [x18], #32
	ldp q22, q23, [x18], #32
	ldp q24, q25, [x18], #32
	ldp q26, q27, [x18], #32
	ldp q28, q29, [x18], #32
	ldp q30, q31, [x18]
	mov x18, x19
	ldp x0, x1, [x18, #KEXEC_ARM64_X_OFFSET(0)]
	ldp x2, x3, [x18, #KEXEC_ARM64_X_OFFSET(2)]
	ldp x4, x5, [x18, #KEXEC_ARM64_X_OFFSET(4)]
	ldp x6, x7, [x18, #KEXEC_ARM64_X_OFFSET(6)]
	ldp x8, x9, [x18, #KEXEC_ARM64_X_OFFSET(8)]
	ldp x10, x11, [x18, #KEXEC_ARM64_X_OFFSET(10)]
	ldp x12, x13, [x18, #KEXEC_ARM64_X_OFFSET(12)]
	ldp x14, x15, [x18, #KEXEC_ARM64_X_OFFSET(14)]
	ldr x16, [x18, #KEXEC_ARM64_X_OFFSET(16)]
	ldr x19, [x18, #KEXEC_ARM64_X_OFFSET(19)]
	ldp x20, x21, [x18, #KEXEC_ARM64_X_OFFSET(20)]
	ldp x22, x23, [x18, #KEXEC_ARM64_X_OFFSET(22)]
	ldp x24, x25, [x18, #KEXEC_ARM64_X_OFFSET(24)]
	ldp x26, x27, [x18, #KEXEC_ARM64_X_OFFSET(26)]
	ldp x28, x29, [x18, #KEXEC_ARM64_X_OFFSET(28)]
	ldr x30, [x18, #KEXEC_ARM64_X_OFFSET(30)]
	/* Code and control have validated identity mappings in the final regime.
	 * Restore the last two scratch registers after activating its SCTLR. */
	ldr w17, [x18, #KEXEC_ARM64_LEVEL_OFFSET]
	cmp w17, #KEXEC_ARM64_EL2
	b.eq .Lactivate_el2
	ldr x17, [x18, #KEXEC_ARM64_MMU_SCTLR_OFFSET]
	msr sctlr_el1, x17
	b .Lactivated
.Lactivate_el2:
	ldr x17, [x18, #KEXEC_ARM64_EL2_SCTLR_OFFSET]
	msr sctlr_el2, x17
.Lactivated:
	isb
	ldr x17, [x18, #KEXEC_ARM64_X_OFFSET(17)]
	ldr x18, [x18, #KEXEC_ARM64_X_OFFSET(18)]
	eret
END_ASM_FUNC(kexec_arm64_trampoline_start)
DECL_ASM_VAR(kexec_arm64_trampoline_end)
END_ASM_VAR(kexec_arm64_trampoline_end)
