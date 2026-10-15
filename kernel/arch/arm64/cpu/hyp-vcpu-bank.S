/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Baseline EL1 banks; optional lower-EL state is accessed only when present. */

#include<asm.h>
#include<kernel/core/asm.h>
#include"hyp-vcpu.h"

.section .hyp.text,"ax",@progbits

.macro save_sys reg, index
	mrs x2, \reg
	str x2, [x0, #NBANK_SYSREG(\index)]
.endm

.macro load_sys reg, index
	ldr x2, [x0, #NBANK_SYSREG(\index)]
	msr \reg, x2
.endm

/* x0=bank, x1=implemented feature mask. ACTLR is always trapped/virtual. */
DECL_ASM_FUNC(hyp_vcpu_save_bank)
	mrs x2, sp_el0
	mrs x3, sp_el1
	stp x2, x3, [x0, #NBANK_SP0]
	save_sys cpacr_el1, NSYS_CPACR
	save_sys contextidr_el1, NSYS_CONTEXTIDR
	save_sys csselr_el1, NSYS_CSSELR
	save_sys mair_el1, NSYS_MAIR
	save_sys amair_el1, NSYS_AMAIR
	save_sys vbar_el1, NSYS_VBAR
	save_sys elr_el1, NSYS_ELR
	save_sys spsr_el1, NSYS_SPSR
	save_sys esr_el1, NSYS_ESR
	save_sys far_el1, NSYS_FAR
	save_sys par_el1, NSYS_PAR
	save_sys afsr0_el1, NSYS_AFSR0
	save_sys afsr1_el1, NSYS_AFSR1
	save_sys tpidr_el0, NSYS_TPIDR0
	save_sys tpidrro_el0, NSYS_TPIDRRO
	save_sys tpidr_el1, NSYS_TPIDR1
	save_sys cntkctl_el1, NSYS_CNTKCTL
	tst x1, #NFEAT_EMUL_PTIMER
	b.ne .Lbank_save_no_ptimer
	save_sys cntp_ctl_el0, NSYS_CNTP_CTL
	save_sys cntp_cval_el0, NSYS_CNTP_CVAL
.Lbank_save_no_ptimer:
	save_sys cntv_ctl_el0, NSYS_CNTV_CTL
	save_sys cntv_cval_el0, NSYS_CNTV_CVAL
	save_sys ttbr0_el1, NSYS_TTBR0
	save_sys ttbr1_el1, NSYS_TTBR1
	save_sys tcr_el1, NSYS_TCR
	save_sys sctlr_el1, NSYS_SCTLR
	tst x1, #NFEAT_SVE
	b.eq .Lbank_save_no_sve
	save_sys S3_0_C1_C2_0, NSYS_ZCR
.Lbank_save_no_sve:
	tst x1, #NFEAT_SME
	b.eq .Lbank_save_no_sme
	save_sys S3_0_C1_C2_6, NSYS_SMCR
	save_sys S3_3_C13_C0_5, NSYS_TPIDR2
.Lbank_save_no_sme:
	tst x1, #NFEAT_MTE
	b.eq .Lbank_save_no_mte
	save_sys S3_0_C1_C0_6, NSYS_GCR
	save_sys S3_0_C1_C0_5, NSYS_RGSR
	save_sys S3_0_C5_C6_0, NSYS_TFSR
	save_sys S3_0_C5_C6_1, NSYS_TFSRE0
.Lbank_save_no_mte:
	tst x1, #NFEAT_SCXT
	b.eq .Lbank_save_done
	save_sys S3_0_C13_C0_7, NSYS_SCXTNUM
.Lbank_save_done:
	ret
END_ASM_FUNC(hyp_vcpu_save_bank)

/* Caller keeps both EL1 walks disabled until after Stage2/HCR selection.
 * Restore SCTLR then TCR last, so no transient walk uses the wrong bank. */
DECL_ASM_FUNC(hyp_vcpu_load_bank)
	msr cntp_ctl_el0, xzr
	msr cntv_ctl_el0, xzr
	load_sys ttbr0_el1, NSYS_TTBR0
	load_sys ttbr1_el1, NSYS_TTBR1
	load_sys mair_el1, NSYS_MAIR
	load_sys amair_el1, NSYS_AMAIR
	load_sys cpacr_el1, NSYS_CPACR
	load_sys contextidr_el1, NSYS_CONTEXTIDR
	load_sys csselr_el1, NSYS_CSSELR
	load_sys vbar_el1, NSYS_VBAR
	load_sys elr_el1, NSYS_ELR
	load_sys spsr_el1, NSYS_SPSR
	load_sys esr_el1, NSYS_ESR
	load_sys far_el1, NSYS_FAR
	load_sys par_el1, NSYS_PAR
	load_sys afsr0_el1, NSYS_AFSR0
	load_sys afsr1_el1, NSYS_AFSR1
	load_sys tpidr_el0, NSYS_TPIDR0
	load_sys tpidrro_el0, NSYS_TPIDRRO
	load_sys tpidr_el1, NSYS_TPIDR1
	load_sys cntkctl_el1, NSYS_CNTKCTL
	tst x1, #NFEAT_EMUL_PTIMER
	b.ne .Lbank_load_no_ptimer_cval
	load_sys cntp_cval_el0, NSYS_CNTP_CVAL
.Lbank_load_no_ptimer_cval:
	load_sys cntv_cval_el0, NSYS_CNTV_CVAL
	tst x1, #NFEAT_SVE
	b.eq .Lbank_load_no_sve
	load_sys S3_0_C1_C2_0, NSYS_ZCR
.Lbank_load_no_sve:
	tst x1, #NFEAT_SME
	b.eq .Lbank_load_no_sme
	load_sys S3_0_C1_C2_6, NSYS_SMCR
	load_sys S3_3_C13_C0_5, NSYS_TPIDR2
.Lbank_load_no_sme:
	tst x1, #NFEAT_MTE
	b.eq .Lbank_load_no_mte
	load_sys S3_0_C1_C0_6, NSYS_GCR
	load_sys S3_0_C1_C0_5, NSYS_RGSR
	load_sys S3_0_C5_C6_0, NSYS_TFSR
	load_sys S3_0_C5_C6_1, NSYS_TFSRE0
.Lbank_load_no_mte:
	tst x1, #NFEAT_SCXT
	b.eq .Lbank_load_common
	load_sys S3_0_C13_C0_7, NSYS_SCXTNUM
.Lbank_load_common:
	ldp x2, x3, [x0, #NBANK_SP0]
	msr sp_el0, x2
	msr sp_el1, x3
	tst x1, #NFEAT_EMUL_PTIMER
	b.ne .Lbank_load_no_ptimer_ctl
	load_sys cntp_ctl_el0, NSYS_CNTP_CTL
.Lbank_load_no_ptimer_ctl:
	load_sys cntv_ctl_el0, NSYS_CNTV_CTL
	load_sys sctlr_el1, NSYS_SCTLR
	isb
	load_sys tcr_el1, NSYS_TCR
	isb
	ret
END_ASM_FUNC(hyp_vcpu_load_bank)

DECL_ASM_FUNC(hyp_vcpu_block_walks)
	mrs x1, tcr_el1
	orr x1, x1, #(1<<7)
	orr x1, x1, #(1<<23)
	msr tcr_el1, x1
	isb
	mrs x1, sctlr_el1
	orr x1, x1, #1
	msr sctlr_el1, x1
	isb
	dsb nsh
	ret
END_ASM_FUNC(hyp_vcpu_block_walks)
