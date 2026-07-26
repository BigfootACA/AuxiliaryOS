/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 CPU running context
 *
 */

#ifndef _ARM_CONTEXT_H
#define _ARM_CONTEXT_H
typedef struct cpu_context_arm cpu_context_arm;
typedef struct cpu_context_arm cpu_context_arm32;
typedef struct cpu_context_arm cpu_context_aarch32;
#if defined(HAVE_uint32_t)&&defined(static_assert)
struct cpu_context_arm{
	uint32_t r0,r1,r2,r3,r4;
	uint32_t r5,r6,r7,r8,r9;
	uint32_t r10,r11,r12;
	uint32_t fp,lr,sp,pc;
	uint64_t d0,d1,d2,d3,d4;
	uint64_t d5,d6,d7,d8,d9;
	uint64_t d10,d11,d12,d13,d14;
	uint64_t d15,d16,d17,d18,d19;
	uint64_t d20,d21,d22,d23,d24;
	uint64_t d25,d26,d27,d28,d29;
	uint64_t d30,d31;
	uint64_t q0[2],q1[2],q2[2],q3[2],q4[2];
	uint64_t q5[2],q6[2],q7[2],q8[2],q9[2];
	uint64_t q10[2],q11[2],q12[2],q13[2];
	uint64_t q14[2],q15[2];
	uint32_t elr,spsr,fpsr,esr,far,daif;
};
#define HAVE_cpu_context_arm
static_assert(sizeof(cpu_context_arm)==608,"cpu_context_arm size mismatch");
#endif
#endif