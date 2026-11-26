/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* EL1 guest entry with owned state and private EL2 translation. */

#include<asm.h>
#include<defines.h>
#include<errno.h>
#include<kernel/core/asm.h>
#include<hyp.h>
#include"hyp-scope.h"
#include"hyp-vcpu.h"
#include"hyp-vcpu-alias.h"

/* PoC-by-VA maintenance uses the installed guest S1/S2, as in KVM.
 * Trap PoU by default and always trap set/way maintenance. */
#define GUEST_HCR ((1<<31)|(1<<35)|(1<<36)|(1<<37)|(1<<58)| \
	(1<<26)|(1<<25)|(1<<24)|(1<<22)|(1<<21)|(1<<20)|(1<<19)| \
	(1<<18)|(1<<17)|(1<<16)|(1<<15)|(1<<14)|(1<<13)|(1<<10)|(1<<9)| \
	(1<<5)|(1<<4)|(1<<3)|(1<<2)|(1<<1)|(1<<0))
#define GUEST_CPTR ((1<<30)|(1<<20)|(1<<13)|(1<<12)|(1<<9)|(1<<8)|0xff)
#define HCR_TPU_BIT 24
#define GUEST_PMUSERENR 1
#define GUEST_MDCR ((1<<27)|(1<<19)|(1<<14)|(1<<11)|(1<<10)|(1<<9)|(1<<8)|(1<<6)|(1<<5))
#define MDCR_TDE (1<<8)
#define GUEST_ICH_HCR ((1<<14)|(1<<12)|(1<<11)|(1<<10))
#define HCR_E2H_BIT 34
#define HCR_VIRQ_BIT 7
#define HCR_VFIQ_BIT 6
#define HCR_NV_BIT 42
#define HCR_NV1_BIT 43
#define HCR_AT_BIT 44
#define HCR_TRVM_BIT 30
#define CPTR_TFP_BIT 10
#define CPTR_TZ_BIT 8
#define ESR_EC_SHIFT 26
#define ESR_EC_HVC64 0x16
#define ESR_EC_SMC64 0x17
#define ESR_EC_SYS64 0x18
#define ESR_EC_WFX 0x01
#define ESR_EC_DABT_LOW 0x24

.section .hyp.text,"ax",@progbits

.macro save_hyp reg, index
	mrs x1, \reg
	str x1, [x20, #NHYP_VALUE(\index)]
.endm

.macro load_hyp reg, index
	ldr x1, [x20, #NHYP_VALUE(\index)]
	msr \reg, x1
.endm

DECL_ASM_FUNC(hyp_proc_call_tlbi_vmid)
	ldr x1, [x0, #HYP_CONTEXT_X(1)]
	cbz x1, .Lvcpu_invalid
	cmp x1, #255
	b.hi .Lvcpu_invalid
	mrs x2, vttbr_el2
	lsl x1, x1, #48
	msr vttbr_el2, x1
	isb
	dsb ishst
	tlbi vmalls12e1is
	dsb ish
	isb
	msr vttbr_el2, x2
	isb
	b hyp_proc_call_nop
END_ASM_FUNC(hyp_proc_call_tlbi_vmid)

DECL_ASM_FUNC(hyp_proc_call_timer_ack)
	msr cnthp_ctl_el2, xzr
	isb
	b hyp_proc_call_nop
END_ASM_FUNC(hyp_proc_call_timer_ack)

DECL_ASM_FUNC(hyp_proc_call_vcpu_run)
	ldr x1, [x0, #HYP_CONTEXT_RESERVED]
	tbz x1, #0, .Lvcpu_permission
	mrs x1, hcr_el2
	tbnz x1, #HCR_E2H_BIT, hyp_proc_call_vcpu_run_vhe
hyp_vcpu_run_common:
	.globl hyp_vcpu_run_common
	ldr x20, [x0, #HYP_CONTEXT_X(1)]
	add x2, x0, #HYP_CONTEXT_SIZE
	ldr x1, [x2, #HYP_SCOPE_CONTEXT]
	cmp x20, x1
	b.ne .Lvcpu_invalid
	ldr x1, [x2, #HYP_SCOPE_CONTEXT_SIZE]
	cmp x1, #NATIVE_VCPU_SIZE
	b.lo .Lvcpu_invalid
	ldr x1, [x20, #NCTX_MAGIC]
	ldr x2, =NATIVE_VCPU_MAGIC
	cmp x1, x2
	b.ne .Lvcpu_invalid
	ldr x1, [x20, #NCTX_SIZE]
	cmp x1, #NATIVE_VCPU_SIZE
	b.ne .Lvcpu_invalid
	ldr x1, [x20, #NCTX_VMID]
	cbz x1, .Lvcpu_invalid
	cmp x1, #255
	b.hi .Lvcpu_invalid
	ldr x1, [x20, #(NATIVE_VCPU_GUEST+NBANK_PSTATE)]
	and x1, x1, #31
	cmp x1, #5
	b.eq .Lvcpu_mode_ok
	cmp x1, #4
	b.eq .Lvcpu_mode_ok
	cbnz x1, .Lvcpu_invalid
.Lvcpu_mode_ok:
	ldr x2, [x20, #NCTX_RUN_FLAGS]
	bic x3, x2, #NRUN_ALL
	cbnz x3, .Lvcpu_invalid
	tbz x2, #NRUN_NATIVE_POU_BIT, .Lvcpu_pou_policy
	tbnz x2, #NRUN_NV_EL2_BIT, .Lvcpu_invalid
.Lvcpu_pou_policy:
	tbz x2, #NRUN_NV_LOWER_WRITES_BIT, .Lvcpu_lower_read_policy
	tbz x2, #NRUN_NV_LOWER_CONTROLS_BIT, .Lvcpu_invalid
.Lvcpu_lower_read_policy:
	tbz x2, #NRUN_NV_LOWER_CONTROLS_BIT, .Lvcpu_lower_ready
	tbz x2, #NRUN_NV_EL2_BIT, .Lvcpu_invalid
.Lvcpu_lower_ready:
	tbz x2, #NRUN_NV_CONTEXT_BIT, .Lvcpu_context_ready
	tbz x2, #NRUN_NV_EL2_BIT, .Lvcpu_invalid
	ldr x3, [x20, #NCTX_NV_HCR]
	tbz x3, #31, .Lvcpu_invalid
	ldr x4, =NATIVE_NV_HCR_ALLOWED
	bic x3, x3, x4
	cbnz x3, .Lvcpu_invalid
.Lvcpu_context_ready:
	tbz x2, #NRUN_NV_AT_TRANSLATION_FAULTS_BIT, .Lvcpu_vector_restore_policy
	tbz x2, #NRUN_NV_EL2_BIT, .Lvcpu_invalid
	tbz x2, #NRUN_NV_AT_BIT, .Lvcpu_invalid
.Lvcpu_vector_restore_policy:
	tbz x2, #NRUN_NV_RESTORE_VBAR_BIT, .Lvcpu_zero_vector_policy
	tbz x2, #NRUN_NV_EL2_BIT, .Lvcpu_invalid
.Lvcpu_zero_vector_policy:
	tbz x2, #NRUN_NV_ZERO_VBAR_BIT, .Lvcpu_sctlr_policy
	tbz x2, #NRUN_NV_EL2_BIT, .Lvcpu_invalid
.Lvcpu_sctlr_policy:
	tbz x2, #NRUN_NV_SCTLR_WRITES_BIT, .Lvcpu_register_policy
	tbz x2, #NRUN_NV_EL2_BIT, .Lvcpu_invalid
.Lvcpu_register_policy:
	tbz x2, #NRUN_NV_REGISTERS_BIT, .Lvcpu_at_policy
	tbz x2, #NRUN_NV_EL2_BIT, .Lvcpu_invalid
.Lvcpu_at_policy:
	tbz x2, #NRUN_NV_AT_BIT, .Lvcpu_fault_policy
	tbz x2, #NRUN_NV_EL2_BIT, .Lvcpu_invalid
.Lvcpu_fault_policy:
	tbz x2, #NRUN_NV_FAULT_TRAPS_BIT, .Lvcpu_nv_policy
	tbz x2, #NRUN_NV_EL2_BIT, .Lvcpu_invalid
.Lvcpu_nv_policy:
	tbz x2, #NRUN_NV_EL2_BIT, .Lvcpu_nv_ready
	/* NV leaves the physical state ABI at EL1. Never let this policy
	 * operate on EL0 or consume virtual EL1 writes via the fast path. */
	cbz x1, .Lvcpu_invalid
	tbnz x2, #0, .Lvcpu_invalid
	mrs x1, id_aa64mmfr2_el1
	ubfx x1, x1, #NID_MMFR2_NV_SHIFT, #4
	cmp x1, #NID_MMFR2_NV_BASE
	b.eq .Lvcpu_nv_ready
	cmp x1, #NID_MMFR2_NV2
	b.ne .Lvcpu_unsupported
.Lvcpu_nv_ready:
	str xzr, [x20, #NCTX_ASSIST_DEADLINE]
	/* The client's vector grant is scoped to this entry. Neither a zero
	 * write nor a prior run can enlarge or retain the granted address. */
	ldr x1, [x20, #(NATIVE_VCPU_GUEST+NBANK_SYSREG(NSYS_VBAR))]
	bic x1, x1, #0x7ff
	str x1, [x20, #NCTX_VBAR_RESTORE]
	/* A CPU feature bit does not prove SCR_EL3.FGTEn permits access. Until
	 * a secure grant is represented, accept the fault-bank policy only on
	 * systems without EL3, before touching any optional FGT register. */
	tbz x2, #NRUN_NV_FAULT_TRAPS_BIT, .Lvcpu_fault_traps_ready
	mrs x1, id_aa64pfr0_el1
	ubfx x1, x1, #NID_PFR0_EL3_SHIFT, #4
	cbnz x1, .Lvcpu_unsupported
	mrs x1, id_aa64mmfr0_el1
	ubfx x1, x1, #NID_MMFR0_FGT_SHIFT, #4
	cmp x1, #NID_MMFR0_FGT_BASE
	b.eq .Lvcpu_fault_traps_ready
	cmp x1, #NID_MMFR0_FGT2
	b.ne .Lvcpu_unsupported
.Lvcpu_fault_traps_ready:
	ldr x1, [x20, #NCTX_BUDGET]
	cbz x1, .Lvcpu_invalid
	mrs x2, cntfrq_el0
	add x2, x2, #99
	mov x3, #100
	udiv x2, x2, x3
	cmp x1, x2
	b.hi .Lvcpu_invalid
	mrs x21, id_aa64pfr0_el1
	ubfx x1, x21, #16, #4
	cmp x1, #15
	b.eq .Lvcpu_unsupported
	/* Until MPAM is owned by an engine, never expose its physical controls. */
	ubfx x1, x21, #40, #4
	cbnz x1, .Lvcpu_unsupported
	mov x22, xzr
	ldr x1, [x20, #NCTX_RUN_FLAGS]
	tbz x1, #NRUN_NV_FAULT_TRAPS_BIT, .Lvcpu_no_fault_traps
	orr x22, x22, #NFEAT_NV_FAULT_TRAPS
.Lvcpu_no_fault_traps:
	ubfx x1, x21, #32, #4
	cbz x1, .Lvcpu_no_sve
	orr x22, x22, #NFEAT_SVE
.Lvcpu_no_sve:
	mrs x23, id_aa64pfr1_el1
	ubfx x1, x23, #16, #4
	cbnz x1, .Lvcpu_unsupported
	ubfx x1, x23, #24, #4
	cbz x1, .Lvcpu_no_sme
	/* Existing host SME is never discarded or silently converted. */
	orr x22, x22, #NFEAT_SME
	mrs x2, cptr_el2
	mov x1, x2
	hyp_vector_access x1, x22
	msr cptr_el2, x1
	isb
	mrs x1, S3_3_C4_C2_2
	msr cptr_el2, x2
	isb
	cbnz x1, .Lvcpu_busy
.Lvcpu_no_sme:
	ubfx x1, x23, #8, #4
	/* MTE1 supplies instructions only; the control/tag-fault bank needs MTE2. */
	cmp x1, #2
	b.lo .Lvcpu_no_mte
	orr x22, x22, #NFEAT_MTE
.Lvcpu_no_mte:
	ubfx x1, x21, #56, #4
	cmp x1, #2
	b.hs .Lvcpu_scxt
	ubfx x1, x23, #32, #4
	cbz x1, .Lvcpu_no_scxt
.Lvcpu_scxt:
	orr x22, x22, #NFEAT_SCXT
.Lvcpu_no_scxt:
	mrs x1, id_aa64mmfr1_el1
	ubfx x1, x1, #40, #4
	cbz x1, .Lvcpu_no_hcx
	orr x22, x22, #NFEAT_HCX
.Lvcpu_no_hcx:
	ubfx x1, x21, #24, #4
	cbz x1, .Lvcpu_no_gicv3
	mrs x1, ICC_SRE_EL2
	tbz x1, #0, .Lvcpu_no_gicv3
	orr x22, x22, #NFEAT_GICV3
.Lvcpu_no_gicv3:
	mrs x1, S3_0_C0_C4_2
	ubfx x1, x1, #32, #4
	cbz x1, .Lvcpu_no_fpmr
	orr x22, x22, #NFEAT_FPMR
.Lvcpu_no_fpmr:
	/* Host profiling buffers must not follow a replaced EL1 translation.
	 * This kernel exposes PMU counters, not active SPE/TRBE/BRBE streams. */
	mrs x1, id_aa64dfr0_el1
	ldr x3, [x20, #(NATIVE_VCPU_GUEST_DEBUG+NDEBUG_ID)]
	cbz x3, .Lvcpu_debug_ready
	ldr x2, [x20, #NCTX_RUN_FLAGS]
	tbnz x2, #NRUN_NV_EL2_BIT, .Lvcpu_invalid
	and x2, x1, #15
	cmp x2, #ARM64_DEBUG_VERSION
	b.lo .Lvcpu_unsupported
	cmp x2, #ARM64_DEBUG_MAX_LEGACY_VERSION
	b.hi .Lvcpu_unsupported
	ldr x4, =ARM64_DEBUG_COUNT_MASK
	eor x2, x3, x1
	tst x2, x4
	b.ne .Lvcpu_unsupported
.Lvcpu_debug_ready:
	ubfx x2, x1, #32, #4
	cbz x2, .Lvcpu_no_spe_stream
	mrs x2, S3_0_C9_C9_0
	tst x2, #3
	b.ne .Lvcpu_busy
.Lvcpu_no_spe_stream:
	ubfx x2, x1, #44, #4
	cbz x2, .Lvcpu_no_trbe_stream
	mrs x2, S3_0_C9_C11_0
	tbnz x2, #0, .Lvcpu_busy
.Lvcpu_no_trbe_stream:
	ubfx x2, x1, #52, #4
	cbz x2, .Lvcpu_no_brbe_stream
	mrs x2, S2_1_C9_C0_0
	tst x2, #3
	b.ne .Lvcpu_busy
.Lvcpu_no_brbe_stream:
	str x22, [x20, #NCTX_FEATURES]
	str xzr, [x20, #NCTX_EXIT]
	save_hyp hcr_el2, NHYP_HCR
	save_hyp cptr_el2, NHYP_CPTR
	save_hyp mdcr_el2, NHYP_MDCR
	save_hyp vttbr_el2, NHYP_VTTBR
	save_hyp vtcr_el2, NHYP_VTCR
	save_hyp cnthctl_el2, NHYP_CNTHCTL
	save_hyp cntvoff_el2, NHYP_CNTVOFF
	save_hyp vpidr_el2, NHYP_VPIDR
	save_hyp vmpidr_el2, NHYP_VMPIDR
	save_hyp cnthp_ctl_el2, NHYP_CNTHP_CTL
	save_hyp cnthp_cval_el2, NHYP_CNTHP_CVAL
	save_hyp sctlr_el2, NHYP_SCTLR
	save_hyp tpidr_el2, NHYP_TPIDR
	save_hyp hstr_el2, NHYP_HSTR
	save_hyp mdscr_el1, NHYP_MDSCR
	str xzr, [x20, #NHYP_VALUE(NHYP_PMU)]
	mrs x1, id_aa64dfr0_el1
	ubfx x1, x1, #8, #4
	cbz x1, .Lvcpu_save_no_pmu
	mov x1, #1
	str x1, [x20, #NHYP_VALUE(NHYP_PMU)]
	save_hyp pmuserenr_el0, NHYP_PMUSER
	save_hyp pmselr_el0, NHYP_PMSELR
.Lvcpu_save_no_pmu:
	tst x22, #NFEAT_NV_FAULT_TRAPS
	b.eq .Lvcpu_save_no_fault_traps
	save_hyp S3_4_C1_C1_4, NHYP_HFGRTR
	save_hyp S3_4_C1_C1_5, NHYP_HFGWTR
.Lvcpu_save_no_fault_traps:
	tst x22, #NFEAT_HCX
	b.eq .Lvcpu_save_no_hcx
	save_hyp S3_4_C1_C2_2, NHYP_HCRX
.Lvcpu_save_no_hcx:
	tst x22, #NFEAT_FPMR
	b.eq .Lvcpu_save_no_fpmr
	save_hyp S3_3_C4_C4_2, NHYP_FPMR
.Lvcpu_save_no_fpmr:
	tst x22, #NFEAT_GICV3
	b.eq .Lvcpu_save_no_gic
	save_hyp ICH_HCR_EL2, NHYP_ICH_HCR
	save_hyp ICH_VMCR_EL2, NHYP_ICH_VMCR
	save_hyp ICC_SRE_EL2, NHYP_ICC_SRE
.Lvcpu_save_no_gic:
	/* MTE system-register access at EL2 is UNDEFINED with SCTLR_EL2.ATA=0,
	 * even while HCR_EL2.ATA permits the suspended EL1 host to use MTE. */
	tst x22, #NFEAT_MTE
	b.eq .Lvcpu_host_tag_access
	ldr x1, [x20, #NHYP_VALUE(NHYP_SCTLR)]
	orr x1, x1, #(1<<43)
	msr sctlr_el2, x1
	isb
.Lvcpu_host_tag_access:
	/* Save all host vectors before any lower-EL vector-length change. */
	ldr x1, [x20, #NHYP_VALUE(NHYP_CPTR)]
	hyp_vector_access x1, x22
	msr cptr_el2, x1
	isb
	add x0, x20, #NATIVE_VCPU_HOST
	bl hyp_vcpu_save_fp
	tst x22, #NFEAT_SVE
	b.eq .Lvcpu_saved_vectors
	mov x0, x20
	bl hyp_vcpu_save_sve
.Lvcpu_saved_vectors:
	add x0, x20, #NATIVE_VCPU_HOST
	mov x1, x22
	bl hyp_vcpu_save_bank
	bl hyp_vcpu_block_walks
	guest_msr cntp_ctl_el0, S3_5_C14_C2_1, xzr
	guest_msr cntv_ctl_el0, S3_5_C14_C3_1, xzr
	msr mdscr_el1, xzr
	isb
	mov x0, x20
	bl hyp_vcpu_load_debug
	ldr x1, =GUEST_MDCR
	ldr x2, [x20, #(NATIVE_VCPU_GUEST_DEBUG+NDEBUG_ID)]
	cbz x2, .Lvcpu_debug_trap
	bic x1, x1, #MDCR_TDE
.Lvcpu_debug_trap:
	msr mdcr_el2, x1
	ldr x1, [x20, #NHYP_VALUE(NHYP_PMU)]
	cbz x1, .Lvcpu_guest_no_pmu
	/* Keep physical EL0 PMU access enabled only so MDCR_EL2.TPM can
	 * deliver it to this EL2 bank; the frontend owns the guest view.
	 * Leave CR/ER clear because QEMU checks them before TPM. */
	mov x1, #GUEST_PMUSERENR
	msr pmuserenr_el0, x1
	msr pmselr_el0, xzr
.Lvcpu_guest_no_pmu:
	mov x1, #0xffff
	msr hstr_el2, x1
	tst x22, #NFEAT_NV_FAULT_TRAPS
	b.eq .Lvcpu_guest_no_fault_traps
	ldr x1, [x20, #NHYP_VALUE(NHYP_HFGRTR)]
	orr x1, x1, #NFGT_FAULTS
	msr S3_4_C1_C1_4, x1
	ldr x1, [x20, #NHYP_VALUE(NHYP_HFGWTR)]
	orr x1, x1, #NFGT_FAULTS
	msr S3_4_C1_C1_5, x1
.Lvcpu_guest_no_fault_traps:
	tst x22, #NFEAT_HCX
	b.eq .Lvcpu_guest_no_hcx
	msr S3_4_C1_C2_2, xzr
.Lvcpu_guest_no_hcx:
	tst x22, #NFEAT_FPMR
	b.eq .Lvcpu_guest_no_fpmr
	msr S3_3_C4_C4_2, xzr
.Lvcpu_guest_no_fpmr:
	tst x22, #NFEAT_GICV3
	b.eq .Lvcpu_guest_no_gic
	ldr x1, =GUEST_ICH_HCR
	msr ICH_HCR_EL2, x1
	msr ICH_VMCR_EL2, xzr
	ldr x1, [x20, #NHYP_VALUE(NHYP_ICC_SRE)]
	bic x1, x1, #8
	msr ICC_SRE_EL2, x1
.Lvcpu_guest_no_gic:
	/* Physical timer accesses always trap. Offset physical counters trap
	 * as well on ARMv8.0, which has no CNTPOFF_EL2. */
	ldr x1, [x20, #(NATIVE_VCPU_GUEST+NBANK_CNTPOFF)]
	cmp x1, #0
	cset x1, eq
	mrs x2, hcr_el2
	tbz x2, #34, .Lvcpu_guest_timer_control
	lsl x1, x1, #10
.Lvcpu_guest_timer_control:
	msr cnthctl_el2, x1
	ldr x1, [x20, #(NATIVE_VCPU_GUEST+NBANK_CNTVOFF)]
	msr cntvoff_el2, x1
	mrs x1, midr_el1
	msr vpidr_el2, x1
	ldr x1, [x20, #(NATIVE_VCPU_GUEST+NBANK_SYSREG(NSYS_MPIDR))]
	orr x1, x1, #(1<<31)
	msr vmpidr_el2, x1
	ldr x1, [x20, #NCTX_VTCR]
	msr vtcr_el2, x1
	ldr x1, [x20, #NCTX_ROOT]
	ldr x2, [x20, #NCTX_VMID]
	orr x1, x1, x2, lsl #48
	msr vttbr_el2, x1
	ldr x1, =GUEST_HCR
	ldr x2, [x20, #NCTX_INTERRUPTS]
	/* Metadata bit0 is IRQ, bit1 FIQ; HCR orders VI/VF oppositely. */
	tbz x2, #0, .Lvcpu_no_virq
	orr x1, x1, #(1<<HCR_VIRQ_BIT)
.Lvcpu_no_virq:
	tbz x2, #1, .Lvcpu_no_vfiq
	orr x1, x1, #(1<<HCR_VFIQ_BIT)
.Lvcpu_no_vfiq:
	ldr x2, [x20, #NCTX_RUN_FLAGS]
	tbz x2, #NRUN_NATIVE_POU_BIT, .Lvcpu_pou_ready
	ldr x3, [x20, #(NATIVE_VCPU_GUEST+NBANK_SYSREG(NSYS_SCTLR))]
	mov x4, #0x1005
	and x3, x3, x4
	cmp x3, x4
	b.ne .Lvcpu_pou_ready
	/* As in KVM's HCR_GUEST_FLAGS, VA maintenance uses the guest VMID and
	 * the installed S1/S2 tables. An IPA outside the guest's Stage-2
	 * mapping faults before any physical cache line is touched; no TPU
	 * domain restriction is needed. IC IALLU is local to this PE. The
	 * broadcast IC IALLUIS form affects instruction caches across the
	 * inner-shareable domain but cannot expose another agent's data. */
	bic x1, x1, #(1<<HCR_TPU_BIT)
.Lvcpu_pou_ready:
	tbz x2, #NRUN_NV_EL2_BIT, .Lvcpu_hcr_ready
	orr x1, x1, #(1<<HCR_NV_BIT)
	orr x1, x1, #(1<<HCR_NV1_BIT)
	orr x1, x1, #(1<<HCR_AT_BIT)
	/* Lower SCTLR/TTBR/TCR/MAIR reads belong to the client's EL1 bank,
	 * never the effective physical EL1 controls for its virtual EL2. */
	orr x1, x1, #(1<<HCR_TRVM_BIT)
.Lvcpu_hcr_ready:
	ldr x2, [x20, #NHYP_VALUE(NHYP_HCR)]
	tbz x2, #34, .Lvcpu_hcr_write
	orr x1, x1, #(1ULL<<34)
.Lvcpu_hcr_write:
	msr hcr_el2, x1
	isb
	/* NV/NV1 permission interpretations may be cached. Retire only this
	 * guest VMID while all EL1 walks remain blocked, including migration
	 * onto a PE which last ran a different interpretation of this root. */
	ldr x2, [x20, #NCTX_RUN_FLAGS]
	tbz x2, #NRUN_NV_EL2_BIT, .Lvcpu_nv_flushed
	dsb ishst
	tlbi vmalls12e1is
	dsb ish
	isb
.Lvcpu_nv_flushed:
	add x0, x20, #NATIVE_VCPU_GUEST
	mov x1, x22
	orr x1, x1, #NFEAT_EMUL_PTIMER
	bl hyp_vcpu_load_bank
	add x0, x20, #NATIVE_VCPU_GUEST
	bl hyp_vcpu_load_fp
	/* TZ/TSM also gate EL2 accesses to the lower-EL vector-length registers.
	 * Install guest traps only after restoring that bank at EL2. */
	ldr x1, =GUEST_CPTR
	mrs x2, hcr_el2
	tbz x2, #34, .Lvcpu_cptr_write
	ldr x1, =((3<<20)|(1<<31)|(1<<28))
.Lvcpu_cptr_write:
	msr cptr_el2, x1
	isb
	ldr x1, [x20, #(NATIVE_VCPU_GUEST+NBANK_PC)]
	msr elr_el2, x1
	ldr x1, [x20, #(NATIVE_VCPU_GUEST+NBANK_PSTATE)]
	msr spsr_el2, x1
	mrs x1, cntpct_el0
	ldr x2, [x20, #NCTX_BUDGET]
	/* The physical guest timer is emulated. A larger host run quantum must
	 * still return at its next unmasked deadline; an already asserted level
	 * is left to the injected IRQ so the guest can execute its handler. */
	ldr x3, [x20, #(NATIVE_VCPU_GUEST+NBANK_SYSREG(NSYS_CNTP_CTL))]
	and x3, x3, #3
	cmp x3, #1
	b.ne .Lvcpu_deadline_ready
	ldr x3, [x20, #(NATIVE_VCPU_GUEST+NBANK_CNTPOFF)]
	sub x3, x1, x3
	ldr x4, [x20, #(NATIVE_VCPU_GUEST+NBANK_SYSREG(NSYS_CNTP_CVAL))]
	cmp x3, x4
	b.hs .Lvcpu_deadline_ready
	sub x4, x4, x3
	cmp x4, x2
	csel x2, x4, x2, lo
.Lvcpu_deadline_ready:
	add x1, x1, x2
	msr cnthp_cval_el2, x1
	mov x1, #1
	msr cnthp_ctl_el2, x1
	isb
	/* The flag is inaccessible at EL1 and is checked before every host call. */
	mrs x1, tpidr_el2
	orr x1, x1, #(1<<NATIVE_VCPU_GUEST_ACTIVE_BIT)
	msr tpidr_el2, x1
	add x30, x20, #NATIVE_VCPU_GUEST
	ldp x0, x1, [x30, #NBANK_X(0)]
	ldp x2, x3, [x30, #NBANK_X(2)]
	ldp x4, x5, [x30, #NBANK_X(4)]
	ldp x6, x7, [x30, #NBANK_X(6)]
	ldp x8, x9, [x30, #NBANK_X(8)]
	ldp x10, x11, [x30, #NBANK_X(10)]
	ldp x12, x13, [x30, #NBANK_X(12)]
	ldp x14, x15, [x30, #NBANK_X(14)]
	ldp x16, x17, [x30, #NBANK_X(16)]
	ldp x18, x19, [x30, #NBANK_X(18)]
	ldp x20, x21, [x30, #NBANK_X(20)]
	ldp x22, x23, [x30, #NBANK_X(22)]
	ldp x24, x25, [x30, #NBANK_X(24)]
	ldp x26, x27, [x30, #NBANK_X(26)]
	ldp x28, x29, [x30, #NBANK_X(28)]
	ldr x30, [x30, #NBANK_X(30)]
	eret
.Lvcpu_permission:
	mov x1, #EPERM
	b .Lvcpu_error
.Lvcpu_invalid:
	mov x1, #EINVAL
	b .Lvcpu_error
.Lvcpu_unsupported:
	mov x1, #ENOTSUP
	b .Lvcpu_error
.Lvcpu_busy:
	mov x1, #EBUSY
.Lvcpu_error:
	str x1, [x0, #HYP_CONTEXT_X(0)]
	stp xzr, xzr, [x0, #HYP_CONTEXT_X(1)]
	stp xzr, xzr, [x0, #HYP_CONTEXT_X(3)]
	b hyp_vector_exit
END_ASM_FUNC(hyp_proc_call_vcpu_run)
