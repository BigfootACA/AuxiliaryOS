/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 EL2 architectural state initialization
 *
 */

#include<asm.h>
#include<defines.h>
#include<kernel/core/asm.h>

#define HCR_RW                  (1ULL<<31)
#define HCR_E2H                 (1ULL<<34)
#define HCR_TGE                 (1ULL<<27)
#define HCR_APK                 (1ULL<<40)
#define HCR_API                 (1ULL<<41)
#define HCR_ATA                 (1ULL<<56)
#define CPACR_ZEN               (3ULL<<16)
#define CPACR_FPEN              (3ULL<<20)
#define CPACR_SMEN              (3ULL<<24)
#define CPTR_TZ                 (1ULL<<8)
#define CPTR_TSM                (1ULL<<12)

#define MDCR_E2PB               (3ULL<<12)
#define MDCR_E2TB               (3ULL<<24)

.section .text,"ax",@progbits

/* Clobbers x0-x4. */
.Lhyp_init_hcr:
	mov x0, #HCR_RW
	orr x0, x0, #HCR_APK
	orr x0, x0, #HCR_API
	orr x0, x0, #HCR_ATA
	mrs x1, S3_0_C0_C7_4             /* ID_AA64MMFR4_EL1 */
	mrs x2, id_aa64mmfr1_el1
	push4(x0,x1,x2,x30)
	mov x0, x1
	mov x1, x2
	bl arm64_hyp_host_flags
	mov x3, x0
	pop4(x0,x1,x2,x30)
	tbnz x3, #0, .Lhyp_force_e2h
	tbnz x3, #1, .Lhyp_vhe_candidate

	/* Detect older VHE-only implementations through EL1/EL2 register aliasing. */
	msr hcr_el2, x0
	mov x1, #1
	msr far_el1, x1
	isb
	mov x1, #2
	msr far_el2, x1
	isb
	mrs x1, far_el1
	cmp x1, #2
	b.ne .Lhyp_hcr_done
	b .Lhyp_force_e2h
.Lhyp_vhe_candidate:
#ifdef CONFIG_SELFTEST
	push2(x0,x30)
	bl arm64_vhe_test_disabled
	mov x1, x0
	pop2(x0,x30)
	cbnz x1, .Lhyp_hcr_done
#endif
	/* Absent E2H0 implies VHE and makes E2H RES1; initialise it. */
.Lhyp_force_e2h:
	orr x0, x0, #HCR_E2H
	orr x0, x0, #HCR_TGE
.Lhyp_hcr_done:
.Lhyp_host_selected:
	msr hcr_el2, x0
	isb
	ret

/* Initialize both the EL2 monitor and the lower EL1 execution context. */
.Lhyp_init_execution:
	movz x0, #0x0830
	movk x0, #0x30c5, lsl #16
	msr sctlr_el2, x0
	isb

	movz x0, #0x0800
	movk x0, #0x3050, lsl #16
	mrs x4, hcr_el2
	tbnz x4, #34, .Lhyp_sctlr_el12
	msr sctlr_el1, x0
	msr tpidr_el1, xzr
	b .Lhyp_sctlr_done
.Lhyp_sctlr_el12:
	msr sctlr_el2, x0
	msr S3_5_C1_C0_0, x0            /* SCTLR_EL12 */
	msr tpidr_el1, xzr
.Lhyp_sctlr_done:
	isb
	ret

/* HCRX is present when ID_AA64MMFR1_EL1.HCX is non-zero. */
.Lhyp_init_hcrx:
	mrs x0, id_aa64mmfr1_el1
	ubfx x0, x0, #40, #4
	cbz x0, .Lhyp_hcrx_done
	mov x0, #(1<<11)                 /* MSCEn */
	orr x0, x0, #(1<<14)             /* TCR2En */
	orr x0, x0, #(1<<23)             /* EnFPM */
	mrs x1, id_aa64pfr1_el1
	ubfx x1, x1, #44, #4
	cbz x1, .Lhyp_hcrx_no_gcs
	orr x0, x0, #(1<<22)             /* GCSEn */
.Lhyp_hcrx_no_gcs:
	mrs x1, id_aa64isar1_el1
	ubfx x1, x1, #60, #4
	cbz x1, .Lhyp_hcrx_write
	orr x0, x0, #(1<<1)              /* EnALS */
	cmp x1, #2
	b.lt .Lhyp_hcrx_write
	orr x0, x0, #(1<<2)              /* EnASR */
.Lhyp_hcrx_write:
	msr S3_4_C1_C2_2, x0            /* HCRX_EL2 */
.Lhyp_hcrx_done:
	ret

.Lhyp_init_timers_and_stage2:
	mov x0, #3
	mrs x1, hcr_el2
	tbz x1, #34, .Lhyp_timer_write
	lsl x0, x0, #10
.Lhyp_timer_write:
	msr cnthctl_el2, x0
	msr cntvoff_el2, xzr
	msr cnthp_ctl_el2, xzr
	msr vttbr_el2, xzr
	msr ttbr0_el2, xzr
	msr tcr_el2, xzr
	msr mair_el2, xzr
	msr hstr_el2, xzr
	mrs x0, midr_el1
	mrs x1, mpidr_el1
	msr vpidr_el2, x0
	msr vmpidr_el2, x1

	mrs x0, id_aa64mmfr1_el1
	ubfx x0, x0, #16, #4
	cbz x0, .Lhyp_stage2_done
	msr S3_0_C10_C4_3, xzr          /* LORC_EL1 */
.Lhyp_stage2_done:
	ret

/* Configure PMU, SPE, TRBE and BRBE ownership for the EL1 host. */
.Lhyp_init_debug:
	mrs x4, id_aa64dfr0_el1
	mov x2, xzr
	ubfx x0, x4, #8, #4
	cbz x0, .Lhyp_debug_no_pmu
	cmp x0, #0xf
	b.eq .Lhyp_debug_no_pmu
	mrs x0, pmcr_el0
	ubfx x2, x0, #11, #5
.Lhyp_debug_no_pmu:
	ubfx x0, x4, #32, #4
	cbz x0, .Lhyp_debug_no_spe
	mrs x0, S3_0_C9_C10_7            /* PMBIDR_EL1 */
	tbnz x0, #4, .Lhyp_debug_spe_owned
	mov x0, #0x50
	msr S3_4_C9_C9_0, x0            /* PMSCR_EL2 */
.Lhyp_debug_spe_owned:
	orr x2, x2, #MDCR_E2PB
.Lhyp_debug_no_spe:
	ubfx x0, x4, #44, #4
	cbz x0, .Lhyp_debug_no_trbe
	mrs x0, S3_0_C9_C11_7            /* TRBIDR_EL1 */
	tbnz x0, #4, .Lhyp_debug_no_trbe
	orr x2, x2, #MDCR_E2TB
.Lhyp_debug_no_trbe:
	msr mdcr_el2, x2
	ubfx x0, x4, #52, #4
	cbz x0, .Lhyp_debug_done
	mov x0, #0x18
	msr S2_4_C9_C0_0, x0            /* BRBCR_EL2 */
.Lhyp_debug_done:
	ret

/* Permit EL2 vector extensions while EL0 remains trapped by CPACR_EL1. */
.Lhyp_init_vector_extensions:
	mov x3, #CPACR_FPEN
	mov x7, #CPACR_FPEN
	mrs x0, hcr_el2
	tbz x0, #34, .Lhyp_vector_fp_ready
	msr cptr_el2, x7
	isb
.Lhyp_vector_fp_ready:
	mrs x4, id_aa64pfr0_el1
	ubfx x1, x4, #32, #4
	mov x5, x1
	cbz x1, .Lhyp_vector_no_sve
	orr x3, x3, #(1ULL<<16)
	orr x7, x7, #CPACR_ZEN
	mrs x0, cptr_el2
	mrs x1, hcr_el2
	tbz x1, #34, .Lhyp_sve_nvhe_access
	orr x0, x0, #CPACR_ZEN
	b .Lhyp_sve_access
.Lhyp_sve_nvhe_access:
	bic x0, x0, #CPTR_TZ
.Lhyp_sve_access:
	msr cptr_el2, x0
	isb
	mov x0, #0xf
	msr S3_4_C1_C2_0, x0            /* ZCR_EL2 */
.Lhyp_vector_no_sve:
	mrs x4, id_aa64pfr1_el1
	ubfx x2, x4, #24, #4
	mov x6, x2
	cbz x2, .Lhyp_vector_no_sme
	orr x3, x3, #(1ULL<<24)
	orr x7, x7, #CPACR_SMEN
	mrs x0, cptr_el2
	mrs x1, hcr_el2
	tbz x1, #34, .Lhyp_sme_nvhe_access
	orr x0, x0, #CPACR_SMEN
	b .Lhyp_sme_access
.Lhyp_sme_nvhe_access:
	bic x0, x0, #CPTR_TSM
.Lhyp_sme_access:
	msr cptr_el2, x0
	isb
	mrs x0, sctlr_el2
	orr x0, x0, #(1ULL<<60)          /* EnTP2 */
	msr sctlr_el2, x0
	isb
	mov x0, #0xf
	mrs x1, S3_0_C0_C4_5            /* ID_AA64SMFR0_EL1 */
	tbz x1, #63, .Lhyp_sme_no_fa64
	orr x0, x0, #(1<<31)
.Lhyp_sme_no_fa64:
	ubfx x1, x1, #56, #4
	cbz x1, .Lhyp_sme_no_zt0
	orr x0, x0, #(1<<30)
.Lhyp_sme_no_zt0:
	msr S3_4_C1_C2_6, x0            /* SMCR_EL2 */
	mrs x0, S3_1_C0_C0_6            /* SMIDR_EL1 */
	tbz x0, #15, .Lhyp_vector_no_sme
	msr S3_4_C1_C2_5, xzr           /* SMPRIMAP_EL2 */
.Lhyp_vector_no_sme:
	mrs x4, hcr_el2
	tbnz x4, #34, .Lhyp_vector_vhe
	msr cpacr_el1, x3
	mov x0, #0x33ff
	cbz x5, .Lhyp_vector_no_sve_cptr
	bic x0, x0, #CPTR_TZ
.Lhyp_vector_no_sve_cptr:
	cbz x6, .Lhyp_vector_no_sme_cptr
	bic x0, x0, #CPTR_TSM
.Lhyp_vector_no_sme_cptr:
	msr cptr_el2, x0
	b .Lhyp_vector_done
.Lhyp_vector_vhe:
	msr cptr_el2, x7
	msr S3_5_C1_C0_2, x3            /* CPACR_EL12 */
.Lhyp_vector_done:
	isb
	ret

.Lhyp_init_gic:
	mrs x0, id_aa64pfr0_el1
	ubfx x0, x0, #24, #4
	cbz x0, .Lhyp_gic_no_v3
	mrs x0, ICC_SRE_EL2
	orr x0, x0, #1
	orr x0, x0, #8
	msr ICC_SRE_EL2, x0
	isb
	mrs x0, ICC_SRE_EL2
	tbz x0, #0, .Lhyp_gic_no_v3
	msr ICH_HCR_EL2, xzr
.Lhyp_gic_no_v3:
	mrs x0, S3_0_C0_C4_2            /* ID_AA64PFR2_EL1 */
	ubfx x0, x0, #12, #4
	cbz x0, .Lhyp_gic_done
	movz x0, #0x00ff
	movk x0, #0x001f, lsl #16
	msr S3_4_C12_C9_4, x0           /* ICH_HFGRTR_EL2 */
	movz x0, #0x0065
	movk x0, #0x001e, lsl #16
	msr S3_4_C12_C9_6, x0           /* ICH_HFGWTR_EL2 */
	mov x0, #0x7ff
	msr S3_4_C12_C9_7, x0           /* ICH_HFGITR_EL2 */
	mov x0, #1
	msr S3_4_C12_C11_4, x0          /* ICH_VCTLR_EL2 */
.Lhyp_gic_done:
	ret

/* Disable implemented fine-grained traps which would otherwise catch EL1. */
.Lhyp_init_fgt:
	mrs x3, id_aa64mmfr0_el1
	ubfx x3, x3, #56, #4
	cbz x3, .Lhyp_fgt_done
	mov x0, xzr
	mov x2, xzr
	mrs x4, id_aa64dfr0_el1
	ubfx x1, x4, #32, #4
	cmp x1, #3
	b.lt .Lhyp_fgt_no_spe12
	orr x0, x0, #(1ULL<<62)
	orr x2, x2, #(1ULL<<62)
.Lhyp_fgt_no_spe12:
	ubfx x1, x4, #52, #4
	cbz x1, .Lhyp_fgt_no_brbe
	orr x0, x0, #(7ULL<<59)
	orr x2, x2, #(3ULL<<60)
.Lhyp_fgt_no_brbe:
	msr S3_4_C3_C1_4, x0            /* HDFGRTR_EL2 */
	msr S3_4_C3_C1_5, x2            /* HDFGWTR_EL2 */
	mov x0, xzr
	mov x2, xzr
	cbz x1, .Lhyp_fgt_no_brbe_insn
	orr x2, x2, #(3ULL<<55)
.Lhyp_fgt_no_brbe_insn:
	mrs x1, id_aa64pfr1_el1
	ubfx x4, x1, #24, #4
	cbz x4, .Lhyp_fgt_no_sme
	orr x0, x0, #(3ULL<<54)
.Lhyp_fgt_no_sme:
	mrs x4, S3_0_C0_C7_3            /* ID_AA64MMFR3_EL1 */
	ubfx x1, x4, #8, #4
	cbz x1, .Lhyp_fgt_no_pie
	orr x0, x0, #(3ULL<<57)
.Lhyp_fgt_no_pie:
	ubfx x1, x4, #16, #4
	cbz x1, .Lhyp_fgt_no_poe
	orr x0, x0, #(1ULL<<59)
.Lhyp_fgt_no_poe:
	mrs x1, id_aa64pfr1_el1
	ubfx x1, x1, #44, #4
	cbz x1, .Lhyp_fgt_no_gcs
	orr x0, x0, #(3ULL<<52)
.Lhyp_fgt_no_gcs:
	msr S3_4_C1_C1_4, x0            /* HFGRTR_EL2 */
	msr S3_4_C1_C1_5, x0            /* HFGWTR_EL2 */
	msr S3_4_C1_C1_6, x2            /* HFGITR_EL2 */
	mrs x1, id_aa64pfr0_el1
	ubfx x1, x1, #44, #4
	cbz x1, .Lhyp_fgt_no_amu
	msr S3_4_C3_C1_6, xzr           /* HAFGRTR_EL2 */
.Lhyp_fgt_no_amu:
	cmp x3, #2
	b.lt .Lhyp_fgt_done
	mov x0, xzr
	mrs x4, id_aa64dfr0_el1
	ubfx x1, x4, #8, #4
	cmp x1, #9
	b.lt .Lhyp_fgt2_no_pmu39
	orr x0, x0, #(7<<2)
.Lhyp_fgt2_no_pmu39:
	ubfx x1, x4, #32, #4
	cbz x1, .Lhyp_fgt2_no_spe_fds
	mrs x1, S3_0_C9_C9_7            /* PMSIDR_EL1 */
	tbz x1, #7, .Lhyp_fgt2_no_spe_fds
	orr x0, x0, #(1<<19)
.Lhyp_fgt2_no_spe_fds:
	msr S3_4_C3_C1_0, x0            /* HDFGRTR2_EL2 */
	msr S3_4_C3_C1_1, x0            /* HDFGWTR2_EL2 */
	msr S3_4_C3_C1_2, xzr           /* HFGRTR2_EL2 */
	msr S3_4_C3_C1_3, xzr           /* HFGWTR2_EL2 */
	msr S3_4_C3_C1_7, xzr           /* HFGITR2_EL2 */
.Lhyp_fgt_done:
	ret

/* Initialize all EL2 state before installing vectors or publishing readiness. */
DECL_ASM_FUNC(hyp_init_el2_state)
	push2(x29,x30)
	movz x0, #0x0830
	movk x0, #0x30c5, lsl #16
	msr sctlr_el2, x0
	isb
	bl .Lhyp_init_hcr
	/* HCR.E2H decides which lower-EL aliases the remaining setup must use. */
	bl .Lhyp_init_execution
	bl .Lhyp_init_hcrx
	bl .Lhyp_init_timers_and_stage2
	bl .Lhyp_init_debug
	bl .Lhyp_init_vector_extensions
	bl .Lhyp_init_gic
	bl .Lhyp_init_fgt
	pop2(x29,x30)
	ret
END_ASM_FUNC(hyp_init_el2_state)
