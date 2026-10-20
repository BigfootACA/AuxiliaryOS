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
#define EXIT_EC_ERET64 0x1a
#define EXIT_EC_WFX 0x01
#define EXIT_EC_DABT_LOW 0x24

.section .hyp.text,"ax",@progbits

.macro restore_hyp reg, index
	ldr x1, [x20, #NHYP_VALUE(\index)]
	msr \reg, x1
.endm

/* Complete guest-only TLBI without retiring the suspended host's bank. Keep
 * the exact decoding and VMID-scoped superset used by the full exit below.
 * Cache-disabled boot has no guest cache lines to invalidate: the host has
 * retired all owned backing before entry, and the private EL2 map does not
 * contain guest RAM. Only DC IVAC uses that cache-disabled shortcut. Neither
 * shortcut touches guest RAM or restarts the independent preemption deadline. */
DECL_ASM_FUNC(hyp_vcpu_trap)
	ldr x1, [sp, #HYP_CONTEXT_TYPE]
	mov x2, #AARCH64_EXC_SYNC_AARCH64
	cmp x1, x2
	b.ne hyp_vcpu_exit
	ldr x1, [sp, #HYP_CONTEXT_ESR]
	ubfx x2, x1, #26, #6
	cmp x2, #EXIT_EC_SYS64
	b.ne hyp_vcpu_exit
	/* A virtual EL2 instruction can refer to its separate virtual EL1
	 * bank. Its maintenance and control operations belong to the VMM. */
	add x2, sp, #HYP_VECTOR_FRAME_SIZE
	add x2, x2, #HYP_CONTEXT_SIZE
	ldr x2, [x2, #HYP_SCOPE_CONTEXT]
	ldr x2, [x2, #NCTX_RUN_FLAGS]
	tbz x2, #NRUN_NV_EL2_BIT, .Lguest_normal_controls
	mov x6, x2
	bl hyp_vcpu_emulate_context
	cbnz w0, .Lguest_fast_maintenance_complete
	tst x6, #(NRUN_NV_REGISTERS|NRUN_NV_SCTLR_WRITES|NRUN_NV_ZERO_VBAR|NRUN_NV_RESTORE_VBAR)
	b.eq .Lguest_nv_at
	bl hyp_vcpu_emulate_register
	cbnz w0, .Lguest_fast_maintenance_complete
.Lguest_nv_at:
	tbz x6, #NRUN_NV_AT_BIT, hyp_vcpu_exit
	bl hyp_vcpu_emulate_at
	cbz w0, hyp_vcpu_exit
	b .Lguest_fast_maintenance_complete
.Lguest_normal_controls:
	ubfx x2, x1, #20, #2
	cmp x2, #3
	b.eq .Lguest_unchanged_translation
.Lguest_fast_maintenance_decode:
	ubfx x1, x1, #0, #25
	bic x1, x1, #(31<<5)
	ldr x2, =((1<<20)|(1<<17)|(7<<10)|(6<<1))
	cmp x1, x2
	b.ne .Lguest_fast_tlbi_decode
	mrs x1, sctlr_el1
	mov x2, #0x1005
	tst x1, x2
	b.ne hyp_vcpu_exit
	mrs x1, cnthp_ctl_el2
	tbnz x1, #2, hyp_vcpu_exit
	dsb sy
	b .Lguest_fast_maintenance_complete
.Lguest_fast_tlbi_decode:
	bic x1, x1, #(7<<17)
	bic x1, x1, #(4<<1)
	ldr x2, =((1<<20)|(8<<10)|(3<<1))
	cmp x1, x2
	b.ne hyp_vcpu_exit
	ldr x1, [sp, #HYP_CONTEXT_ESR]
	ubfx x1, x1, #17, #3
	cmp x1, #4
	b.lo .Lguest_fast_tlbi
	cmp x1, #5
	b.eq .Lguest_fast_tlbi
	cmp x1, #7
	b.ne hyp_vcpu_exit
.Lguest_fast_tlbi:
	mrs x1, cnthp_ctl_el2
	tbnz x1, #2, hyp_vcpu_exit
	dsb ishst
	tlbi vmalle1is
	dsb ish
	isb
.Lguest_fast_maintenance_complete:
	ldr x1, [sp, #HYP_CONTEXT_ELR]
	add x1, x1, #4
	str x1, [sp, #HYP_CONTEXT_ELR]
	b hyp_vector_exit

.Lguest_unchanged_translation:
	/* The frontend opts in per call while its shared model is stable.
	 * Never consume reads, changed writes or an expired run deadline. */
	tbnz x1, #0, hyp_vcpu_exit
	add x2, sp, #HYP_VECTOR_FRAME_SIZE
	add x2, x2, #HYP_CONTEXT_SIZE
	ldr x2, [x2, #HYP_SCOPE_CONTEXT]
	ldr x2, [x2, #NCTX_RUN_FLAGS]
	tbz x2, #0, hyp_vcpu_exit
	mrs x2, cnthp_ctl_el2
	tbnz x2, #2, hyp_vcpu_exit
	ubfx x2, x1, #5, #5
	cmp x2, #31
	b.eq .Lguest_unchanged_zero
	ldr x2, [sp, x2, lsl #3]
	b .Lguest_unchanged_operand
.Lguest_unchanged_zero:
	mov x2, xzr
.Lguest_unchanged_operand:
	ubfx x1, x1, #0, #25
	bic x1, x1, #(31<<5)
	ldr x3, =((3<<20)|(1<<10))
	cmp x1, x3
	b.ne .Lguest_unchanged_ttbr0
	mrs x3, sctlr_el1
	cmp x2, x3
	b.ne hyp_vcpu_exit
	msr sctlr_el1, x2
	b .Lguest_fast_maintenance_complete
.Lguest_unchanged_ttbr0:
	ldr x3, =((3<<20)|(2<<10))
	cmp x1, x3
	b.ne .Lguest_unchanged_ttbr1
	mrs x3, ttbr0_el1
	cmp x2, x3
	b.ne hyp_vcpu_exit
	msr ttbr0_el1, x2
	b .Lguest_fast_maintenance_complete
.Lguest_unchanged_ttbr1:
	ldr x3, =((3<<20)|(1<<17)|(2<<10))
	cmp x1, x3
	b.ne .Lguest_unchanged_tcr
	mrs x3, ttbr1_el1
	cmp x2, x3
	b.ne hyp_vcpu_exit
	msr ttbr1_el1, x2
	b .Lguest_fast_maintenance_complete
.Lguest_unchanged_tcr:
	ldr x3, =((3<<20)|(2<<17)|(2<<10))
	cmp x1, x3
	b.ne .Lguest_unchanged_mair
	mrs x3, tcr_el1
	cmp x2, x3
	b.ne hyp_vcpu_exit
	msr tcr_el1, x2
	b .Lguest_fast_maintenance_complete
.Lguest_unchanged_mair:
	ldr x3, =((3<<20)|(10<<10)|(2<<1))
	cmp x1, x3
	b.ne hyp_vcpu_exit
	mrs x3, mair_el1
	cmp x2, x3
	b.ne hyp_vcpu_exit
	msr mair_el1, x2
	b .Lguest_fast_maintenance_complete
END_ASM_FUNC(hyp_vcpu_trap)

/* A registered EL2 helper fault resumed at its own recovery continuation.
 * SP is once again the intact original guest frame. Tag an internal error,
 * preserve the guest instruction and restore its physical trap bank for
 * diagnostics before the ordinary host-bank restoration below. */
DECL_ASM_FUNC(hyp_vcpu_helper_abort)
	mov x1, #AARCH64_EXC_SYNC_SPX
	str x1, [sp, #HYP_CONTEXT_TYPE]
	ldr x1, [sp, #HYP_CONTEXT_ELR]
	msr elr_el2, x1
	ldr x1, [sp, #HYP_CONTEXT_ESR]
	msr esr_el2, x1
	b hyp_vcpu_exit
END_ASM_FUNC(hyp_vcpu_helper_abort)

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
	/* HCR.TTLB traps EL1 invalidations. Execute a safe superset while the
	 * guest VTTBR/VMID and translation regime are still installed. */
	mov x25, #0
	ldr x1, [x20, #NCTX_RUN_FLAGS]
	tbnz x1, #NRUN_NV_EL2_BIT, .Lguest_maintenance_done
	ldr x1, [x20, #NCTX_ESR]
	ldr x2, [x20, #NCTX_VECTOR]
	and x3, x2, #AARCH64_EXC_EL_MASK
	mov x4, #AARCH64_EXC_EL_LOW
	cmp x3, x4
	b.ne .Lguest_maintenance_done
	and x2, x2, #AARCH64_EXC_TYPE_MASK
	cmp x2, #AARCH64_EXC_TYPE_SYNC
	b.ne .Lguest_maintenance_done
	ubfx x2, x1, #26, #6
	cmp x2, #EXIT_EC_SYS64
	b.ne .Lguest_maintenance_done
	tbnz x1, #0, .Lguest_maintenance_done
	ubfx x2, x1, #20, #2
	cmp x2, #1
	b.ne .Lguest_maintenance_done
	ubfx x2, x1, #14, #3
	cbnz x2, .Lguest_maintenance_done
	ubfx x2, x1, #10, #4
	cmp x2, #8
	b.eq .Lguest_tlbi_register
	cmp x2, #7
	b.eq .Lguest_icache_operation
	b .Lguest_maintenance_done
.Lguest_tlbi_register:
	ubfx x2, x1, #1, #4
	cmp x2, #3
	b.eq .Lguest_tlbi_operation
	cmp x2, #7
	b.ne .Lguest_maintenance_done
.Lguest_tlbi_operation:
	ubfx x2, x1, #17, #3
	cmp x2, #4
	b.lo .Lguest_tlbi
	cmp x2, #5
	b.eq .Lguest_tlbi
	cmp x2, #7
	b.ne .Lguest_maintenance_done
.Lguest_tlbi:
	dsb ishst
	tlbi vmalle1is
	dsb ish
	isb
	b .Lguest_maintenance_complete
.Lguest_icache_operation:
	/* Global I-cache invalidation, like TLBI, runs before restoring the
	 * host translation regime and under the guest's selected VMID. */
	ubfx x2, x1, #17, #3
	cbnz x2, .Lguest_maintenance_done
	ubfx x2, x1, #1, #4
	cmp x2, #1
	b.eq .Lguest_icache_all
	cmp x2, #5
	b.ne .Lguest_maintenance_done
.Lguest_icache_all:
	dsb ish
	ic ialluis
	dsb ish
	isb
.Lguest_maintenance_complete:
	ldr x1, [x20, #(NATIVE_VCPU_GUEST+NBANK_PC)]
	add x1, x1, #4
	str x1, [x20, #(NATIVE_VCPU_GUEST+NBANK_PC)]
	mov x25, #1
.Lguest_maintenance_done:
	/* Guest SCTLR/TCR have been captured; now prevent any residual guest
	 * walk from observing a partially restored host translation regime. */
	bl hyp_vcpu_block_walks
	/* Do not leave NV-derived entries for a later ordinary EL1 run on
	 * this PE or another PE sharing the VMID. The guest root is still
	 * selected; the suspended host's translations are not invalidated. */
	ldr x1, [x20, #NCTX_RUN_FLAGS]
	tbz x1, #NRUN_NV_EL2_BIT, .Lguest_nv_flushed
	dsb ishst
	tlbi vmalls12e1is
	dsb ish
	isb
.Lguest_nv_flushed:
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
	tst x23, #NFEAT_NV_FAULT_TRAPS
	b.eq .Lguest_restore_no_fault_traps
	restore_hyp S3_4_C1_C1_4, NHYP_HFGRTR
	restore_hyp S3_4_C1_C1_5, NHYP_HFGWTR
.Lguest_restore_no_fault_traps:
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
	cbnz x25, .Lguest_maintenance_exit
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
	cmp x2, #EXIT_EC_ERET64
	b.eq .Lguest_eret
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
	/* A synchronous assisted trap can win arbitration at the independent
	 * deadline. Preserve its unconsumed PC for the next run. */
	tbz x24, #2, .Lguest_result
	ldr x4, [x20, #NCTX_RUN_FLAGS]
	ldr x2, [x20, #NCTX_ESR]
	tbz x2, #25, .Lguest_result
	lsr x3, x2, #32
	cbnz x3, .Lguest_result
	ubfx x2, x2, #0, #25
	bic x2, x2, #(31<<5)
	tbz x4, #NRUN_NV_AT_BIT, .Lguest_register_deadline
	bic x3, x2, #(1<<17)
	ldr x5, =NATIVE_AT_EL2_ISS
	cmp x3, x5
	b.eq .Lguest_assisted_deadline
.Lguest_register_deadline:
	tbnz x4, #NRUN_NV_REGISTERS_BIT, .Lguest_register_read_deadline
	tbnz x2, #0, .Lguest_result
	tbz x4, #NRUN_NV_SCTLR_WRITES_BIT, .Lguest_zero_vector_deadline
	ldr x3, =NATIVE_NV_SCTLR_ISS
	cmp x2, x3
	b.eq .Lguest_assisted_deadline
.Lguest_zero_vector_deadline:
	tbz x4, #NRUN_NV_ZERO_VBAR_BIT, .Lguest_result
	ldr x3, =NATIVE_NV_VBAR_ISS
	cmp x2, x3
	b.eq .Lguest_assisted_deadline
	b .Lguest_result
.Lguest_register_read_deadline:
	bic x2, x2, #1
	ldr x3, =NATIVE_NV_SCTLR_ISS
	cmp x2, x3
	b.eq .Lguest_assisted_deadline
	ldr x3, =NATIVE_NV_VBAR_ISS
	cmp x2, x3
	b.eq .Lguest_assisted_deadline
	ldr x3, =NATIVE_NV_TPIDR_ISS
	cmp x2, x3
	b.ne .Lguest_result
.Lguest_assisted_deadline:
	mov x1, #NEXIT_TIMESLICE
	b .Lguest_result
.Lguest_eret:
	mov x1, #NEXIT_ERET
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
.Lguest_maintenance_exit:
	mov x1, #NEXIT_INTERRUPT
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
