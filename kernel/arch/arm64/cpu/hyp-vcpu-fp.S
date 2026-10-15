/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Complete FPSIMD plus implemented host SVE bank preservation. */

#include<asm.h>
#include<kernel/core/asm.h>
#include"hyp-vcpu.h"

.section .hyp.text,"ax",@progbits

DECL_ASM_FUNC(hyp_vcpu_save_fp)
	add x1, x0, #NBANK_Q
	stp q0, q1, [x1, #0x000]
	stp q2, q3, [x1, #0x020]
	stp q4, q5, [x1, #0x040]
	stp q6, q7, [x1, #0x060]
	stp q8, q9, [x1, #0x080]
	stp q10, q11, [x1, #0x0a0]
	stp q12, q13, [x1, #0x0c0]
	stp q14, q15, [x1, #0x0e0]
	stp q16, q17, [x1, #0x100]
	stp q18, q19, [x1, #0x120]
	stp q20, q21, [x1, #0x140]
	stp q22, q23, [x1, #0x160]
	stp q24, q25, [x1, #0x180]
	stp q26, q27, [x1, #0x1a0]
	stp q28, q29, [x1, #0x1c0]
	stp q30, q31, [x1, #0x1e0]
	mrs x1, fpsr
	mrs x2, fpcr
	str w1, [x0, #NBANK_FPSR]
	str w2, [x0, #NBANK_FPCR]
	ret
END_ASM_FUNC(hyp_vcpu_save_fp)

DECL_ASM_FUNC(hyp_vcpu_load_fp)
	add x1, x0, #NBANK_Q
	ldp q0, q1, [x1, #0x000]
	ldp q2, q3, [x1, #0x020]
	ldp q4, q5, [x1, #0x040]
	ldp q6, q7, [x1, #0x060]
	ldp q8, q9, [x1, #0x080]
	ldp q10, q11, [x1, #0x0a0]
	ldp q12, q13, [x1, #0x0c0]
	ldp q14, q15, [x1, #0x0e0]
	ldp q16, q17, [x1, #0x100]
	ldp q18, q19, [x1, #0x120]
	ldp q20, q21, [x1, #0x140]
	ldp q22, q23, [x1, #0x160]
	ldp q24, q25, [x1, #0x180]
	ldp q26, q27, [x1, #0x1a0]
	ldp q28, q29, [x1, #0x1c0]
	ldp q30, q31, [x1, #0x1e0]
	ldr w1, [x0, #NBANK_FPSR]
	ldr w2, [x0, #NBANK_FPCR]
	msr fpsr, x1
	msr fpcr, x2
	ret
END_ASM_FUNC(hyp_vcpu_load_fp)

.arch_extension sve

/* x0=context, up to2048-bit SVE registers. This code is feature gated by EL2. */
DECL_ASM_FUNC(hyp_vcpu_save_sve)
	add x1, x0, #NATIVE_VCPU_HOST_SVE
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
	str z\n, [x1, #\n, mul vl]
	.endr
	rdvl x2, #1
	str x2, [x0, #NHYP_VALUE(NHYP_SVE_VL)]
	lsl x3, x2, #5
	add x3, x1, x3
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
	str p\n, [x3, #\n, mul vl]
	.endr
	lsl x4, x2, #1
	add x4, x3, x4
	rdffr p15.b
	str p15, [x4]
	ldr p15, [x3, #15, mul vl]
	ret
END_ASM_FUNC(hyp_vcpu_save_sve)

DECL_ASM_FUNC(hyp_vcpu_load_sve)
	add x1, x0, #NATIVE_VCPU_HOST_SVE
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
	ldr z\n, [x1, #\n, mul vl]
	.endr
	rdvl x2, #1
	lsl x3, x2, #5
	add x3, x1, x3
	lsl x4, x2, #1
	add x4, x3, x4
	ldr p15, [x4]
	wrffr p15.b
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
	ldr p\n, [x3, #\n, mul vl]
	.endr
	ret
END_ASM_FUNC(hyp_vcpu_load_sve)
