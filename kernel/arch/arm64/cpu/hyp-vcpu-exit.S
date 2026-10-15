/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Guest exits always restore the suspended host before the scoped RPC ends. */

#include<asm.h>
#include<defines.h>
#include<kernel/core/asm.h>
#include<hyp.h>
#include"hyp-scope.h"
#include"hyp-vcpu.h"

#define EXIT_EC_HVC64 0x16
#define EXIT_EC_SMC64 0x17
#define EXIT_EC_SYS64 0x18
#define EXIT_EC_WFX 0x01
#define EXIT_EC_DABT_LOW 0x24

.section .hyp.text,"ax",@progbits

.macro restore_hyp reg, index
	ldr x1, [x20, #NHYP_VALUE(\index)]
	msr \reg, x1
.endm

DECL_ASM_FUNC(hyp_vcpu_exit)
	mov x21, sp
	add x22, x21, #HYP_VECTOR_FRAME_SIZE
	add x1, x22, #HYP_CONTEXT_SIZE
	ldr x20, [x1, #HYP_SCOPE_CONTEXT]
	/* Stop the independent EL2 deadline before changing any host bank. */
	mrs x24, cnthp_ctl_el2
	msr cnthp_ctl_el2, xzr
	isb
	restore_hyp tpidr_el2, NHYP_TPIDR
	ldr x23, [x20, #NCTX_FEATURES]
	/* The guest's CPTR traps must not trap EL2's own bank save operations. */
	mrs x1, cptr_el2
	bic x1, x1, #(1<<10)
	tst x23, #NFEAT_SVE
	b.eq .Lguest_save_no_sve_access
	bic x1, x1, #(1<<8)
.Lguest_save_no_sve_access:
	tst x23, #NFEAT_SME
	b.eq .Lguest_save_no_sme_access
	bic x1, x1, #(1<<12)
.Lguest_save_no_sme_access:
	msr cptr_el2, x1
	isb
	/* Copy the entire already-saved guest integer frame before using scratch
	 * registers. The suspended host frame lies immediately above this one. */
	add x1, x20, #NATIVE_VCPU_GUEST
	mov x2, x21
	mov x3, #15
.Lguest_copy_gpr:
	ldp x4, x5, [x2], #16
	stp x4, x5, [x1], #16
	subs x3, x3, #1
	b.ne .Lguest_copy_gpr
	ldr x4, [x2]
	str x4, [x1]
	ldp x1, x2, [x21, #HYP_CONTEXT_ELR]
	add x3, x20, #NATIVE_VCPU_GUEST
	stp x1, x2, [x3, #NBANK_PC]
	ldp x1, x2, [x21, #HYP_CONTEXT_ESR]
	stp x1, x2, [x20, #NCTX_ESR]
	ldr x1, [x21, #HYP_CONTEXT_HPFAR]
	ldr x2, [x21, #HYP_CONTEXT_TYPE]
	stp x1, x2, [x20, #NCTX_HPFAR]
	add x0, x20, #NATIVE_VCPU_GUEST
	bl hyp_vcpu_save_fp
	add x0, x20, #NATIVE_VCPU_GUEST
	mov x1, x23
	orr x1, x1, #NFEAT_EMUL_PTIMER
	bl hyp_vcpu_save_bank
	/* Guest SCTLR/TCR have been captured; now prevent any residual guest
	 * walk from observing a partially restored host translation regime. */
	bl hyp_vcpu_block_walks
	msr cntp_ctl_el0, xzr
	msr cntv_ctl_el0, xzr
	restore_hyp hcr_el2, NHYP_HCR
	isb
	restore_hyp vttbr_el2, NHYP_VTTBR
	restore_hyp vtcr_el2, NHYP_VTCR
	restore_hyp cnthctl_el2, NHYP_CNTHCTL
	restore_hyp cntvoff_el2, NHYP_CNTVOFF
	restore_hyp vpidr_el2, NHYP_VPIDR
	restore_hyp vmpidr_el2, NHYP_VMPIDR
	restore_hyp mdcr_el2, NHYP_MDCR
	restore_hyp hstr_el2, NHYP_HSTR
	tst x23, #NFEAT_HCX
	b.eq .Lguest_restore_no_hcx
	restore_hyp S3_4_C1_C2_2, NHYP_HCRX
.Lguest_restore_no_hcx:
	tst x23, #NFEAT_FPMR
	b.eq .Lguest_restore_no_fpmr
	restore_hyp S3_3_C4_C4_2, NHYP_FPMR
.Lguest_restore_no_fpmr:
	tst x23, #NFEAT_GICV3
	b.eq .Lguest_restore_no_gic
	restore_hyp ICC_SRE_EL2, NHYP_ICC_SRE
	isb
	restore_hyp ICH_VMCR_EL2, NHYP_ICH_VMCR
	restore_hyp ICH_HCR_EL2, NHYP_ICH_HCR
.Lguest_restore_no_gic:
	/* Enable host vector access for restoration, then put CPTR back exactly. */
	ldr x1, [x20, #NHYP_VALUE(NHYP_CPTR)]
	bic x1, x1, #(1<<10)
	tst x23, #NFEAT_SVE
	b.eq .Lguest_host_vector_access
	bic x1, x1, #(1<<8)
.Lguest_host_vector_access:
	tst x23, #NFEAT_SME
	b.eq .Lguest_host_sme_access
	bic x1, x1, #(1<<12)
.Lguest_host_sme_access:
	msr cptr_el2, x1
	isb
	add x0, x20, #NATIVE_VCPU_HOST
	mov x1, x23
	bl hyp_vcpu_load_bank
	restore_hyp mdscr_el1, NHYP_MDSCR
	add x0, x20, #NATIVE_VCPU_HOST
	bl hyp_vcpu_load_fp
	tst x23, #NFEAT_SVE
	b.eq .Lguest_restored_vectors
	mov x0, x20
	bl hyp_vcpu_load_sve
.Lguest_restored_vectors:
	restore_hyp sctlr_el2, NHYP_SCTLR
	restore_hyp cptr_el2, NHYP_CPTR
	restore_hyp cnthp_cval_el2, NHYP_CNTHP_CVAL
	restore_hyp cnthp_ctl_el2, NHYP_CNTHP_CTL
	isb
	/* Classify from the immutable captured syndrome, not host registers. */
	ldr x1, [x20, #NCTX_VECTOR]
	and x2, x1, #AARCH64_EXC_EL_MASK
	mov x3, #AARCH64_EXC_EL_LOW
	cmp x2, x3
	b.ne .Lguest_internal
	and x1, x1, #AARCH64_EXC_TYPE_MASK
	cmp x1, #AARCH64_EXC_TYPE_IRQ
	b.eq .Lguest_interrupt
	cmp x1, #AARCH64_EXC_TYPE_FIQ
	b.eq .Lguest_interrupt
	cmp x1, #AARCH64_EXC_TYPE_SYNC
	b.ne .Lguest_fault
	ldr x1, [x20, #NCTX_ESR]
	ubfx x2, x1, #26, #6
	cmp x2, #EXIT_EC_HVC64
	b.eq .Lguest_hvc
	cmp x2, #EXIT_EC_SMC64
	b.eq .Lguest_smc
	cmp x2, #EXIT_EC_SYS64
	b.eq .Lguest_sysreg
	cmp x2, #EXIT_EC_WFX
	b.eq .Lguest_wfx
	cmp x2, #EXIT_EC_DABT_LOW
	b.ne .Lguest_fault
	and x1, x1, #0x3c
	cmp x1, #4
	b.ne .Lguest_fault
	mov x1, #NEXIT_MMIO
	b .Lguest_result
.Lguest_hvc:
	mov x1, #NEXIT_HVC
	b .Lguest_result
.Lguest_smc:
	mov x1, #NEXIT_SMC
	b .Lguest_result
.Lguest_sysreg:
	mov x1, #NEXIT_SYSREG
	b .Lguest_result
.Lguest_wfx:
	and x1, x1, #1
	add x1, x1, #NEXIT_WFI
	ldr x2, [x20, #(NATIVE_VCPU_GUEST+NBANK_PC)]
	add x2, x2, #4
	str x2, [x20, #(NATIVE_VCPU_GUEST+NBANK_PC)]
	b .Lguest_result
.Lguest_interrupt:
	mov x1, #NEXIT_INTERRUPT
	tbz x24, #2, .Lguest_result
	mov x1, #NEXIT_TIMESLICE
	b .Lguest_result
.Lguest_internal:
	mov x1, #NEXIT_INTERNAL
	b .Lguest_result
.Lguest_fault:
	mov x1, #NEXIT_FAULT
.Lguest_result:
	str x1, [x20, #NCTX_EXIT]
	/* Discard only the guest exception frame; host ELR/SPSR/GPRs and the
	 * scoped-root state remain in the original canonical frame. */
	mov sp, x22
	mov x0, sp
	str xzr, [x0, #HYP_CONTEXT_X(0)]
	str x1, [x0, #HYP_CONTEXT_X(1)]
	ldr x1, [x20, #NCTX_ESR]
	str x1, [x0, #HYP_CONTEXT_X(2)]
	ldp x1, x2, [x20, #NCTX_FAR]
	stp x1, x2, [x0, #HYP_CONTEXT_X(3)]
	b hyp_vector_exit
END_ASM_FUNC(hyp_vcpu_exit)
