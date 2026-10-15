/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Bounded Stage-2 translation diagnostic; no guest instructions are entered. */

#include<asm.h>
#include<defines.h>
#include<errno.h>
#include<kernel/core/asm.h>
#include<hyp.h>

#define HCR_VM_BIT 0
#define HCR_TGE_BIT 27
#define HCR_E2H_BIT 34
#define SCTLR_M (1<<0)

.section .hyp.text,"ax",@progbits

/* x1=root PA/VMID0, x2=VTCR, x3=IPA, x4=write, all trusted host inputs.
 * Disabling only EL1 Stage-1 makes AT's input an IPA without mapping any host
 * page tables into the test Stage-2. Every temporary register is restored
 * before returning to EL1. EL2 continues using its own physical stack/code.
 */
DECL_ASM_FUNC(hyp_proc_call_stage2_at)
	mrs x9, hcr_el2
	tbnz x9, #HCR_VM_BIT, .Lstage2_busy
	tbnz x9, #HCR_TGE_BIT, .Lstage2_busy
	ldr x1, [x0, #HYP_CONTEXT_X(1)]
	ldr x2, [x0, #HYP_CONTEXT_X(2)]
	ldr x3, [x0, #HYP_CONTEXT_X(3)]
	ldr x4, [x0, #HYP_CONTEXT_X(4)]
	mrs x11, vtcr_el2
	mrs x12, vttbr_el2
	mrs x13, par_el1
	tbnz x9, #HCR_E2H_BIT, .Lstage2_save_el12
	mrs x10, sctlr_el1
	b .Lstage2_save_done
.Lstage2_save_el12:
	mrs x10, S3_5_C1_C0_0
.Lstage2_save_done:
	dsb sy
	bic x5, x10, #SCTLR_M
	tbnz x9, #HCR_E2H_BIT, .Lstage2_disable_el12
	msr sctlr_el1, x5
	b .Lstage2_disable_done
.Lstage2_disable_el12:
	msr S3_5_C1_C0_0, x5
.Lstage2_disable_done:
	isb
	msr vtcr_el2, x2
	msr vttbr_el2, x1
	orr x5, x9, #(1<<HCR_VM_BIT)
	msr hcr_el2, x5
	isb
	dsb ishst
	tlbi vmalls12e1is
	dsb ish
	isb
	cbz x4, .Lstage2_read
	at s12e1w, x3
	b .Lstage2_at_done
.Lstage2_read:
	at s12e1r, x3
.Lstage2_at_done:
	isb
	mrs x6, par_el1
	/* Retire all test translations before reusing VMID zero for the host. */
	dsb ish
	tlbi vmalls12e1is
	dsb ish
	isb
	msr hcr_el2, x9
	isb
	msr vtcr_el2, x11
	msr vttbr_el2, x12
	tbnz x9, #HCR_E2H_BIT, .Lstage2_restore_el12
	msr sctlr_el1, x10
	b .Lstage2_restore_done
.Lstage2_restore_el12:
	msr S3_5_C1_C0_0, x10
.Lstage2_restore_done:
	msr par_el1, x13
	isb
	str xzr, [x0, #HYP_CONTEXT_X(0)]
	str x6, [x0, #HYP_CONTEXT_X(1)]
	stp xzr, xzr, [x0, #HYP_CONTEXT_X(2)]
	str xzr, [x0, #HYP_CONTEXT_X(4)]
	b hyp_vector_exit
.Lstage2_busy:
	mov x1, #EBUSY
	str x1, [x0, #HYP_CONTEXT_X(0)]
	b hyp_vector_exit
END_ASM_FUNC(hyp_proc_call_stage2_at)
