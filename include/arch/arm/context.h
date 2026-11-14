/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM32 CPU running context
 *
 */

#ifndef _ARM_CONTEXT_H
#define _ARM_CONTEXT_H

/*
 * Assembly receives a cpu_context rather than a cpu_context_arm. The generic
 * header puts two uint64_t fields in front of the architecture union, so the
 * ARM register save area starts at byte 0x10 even on ILP32.
 */
#define CTX_OFF_ARM       0x10
#define CTX_OFF_R(_n)     (CTX_OFF_ARM+((_n)*4))
#define CTX_OFF_SP        (CTX_OFF_ARM+0x34)
#define CTX_OFF_LR        (CTX_OFF_ARM+0x38)
#define CTX_OFF_PC        (CTX_OFF_ARM+0x3c)
#define CTX_OFF_CPSR      (CTX_OFF_ARM+0x40)
#define CTX_OFF_FAR       (CTX_OFF_ARM+0x44)
#define CTX_OFF_FSR       (CTX_OFF_ARM+0x48)
#define CTX_OFF_VECTOR    (CTX_OFF_ARM+0x4c)
#define CTX_OFF_VFP       (CTX_OFF_ARM+0x50)
#define CTX_OFF_FPSCR     (CTX_OFF_ARM+0x150)

#define ARM_CPSR_MODE_USR 0x10
#define ARM_CPSR_MODE_SVC 0x13
#define ARM_CPSR_MODE_MASK 0x1f
#define ARM_CPSR_T        0x20
#define ARM_CPSR_F        0x40
#define ARM_CPSR_I        0x80
#define ARM_CPSR_A        0x100
#define ARM_CPSR_AIF_MASK (ARM_CPSR_A|ARM_CPSR_I|ARM_CPSR_F)

#ifndef _ASM_FILE
typedef struct cpu_context_arm cpu_context_arm;
typedef struct cpu_context_arm cpu_context_arm32;
typedef struct cpu_context_arm cpu_context_aarch32;

#if defined(HAVE_uint32_t)
struct cpu_context_arm{
	union{
		struct{
				uint32_t r0;
				uint32_t r1;
				uint32_t r2;
				uint32_t r3;
				uint32_t r4;
				uint32_t r5;
				uint32_t r6;
				uint32_t r7;
				uint32_t r8;
				uint32_t r9;
			uint32_t r10;
			union{
				uint32_t r11;
				uint32_t fp;
			};
			union{
				uint32_t r12;
				uint32_t ip;
			};
		};
		uint32_t gregs[13];
	};
	uint32_t sp;
	uint32_t lr;
	union{
		uint32_t pc;
		uint32_t elr;
	};
	union{
		uint32_t cpsr;
		uint32_t spsr;
	};
	union{
		uint32_t far;
		uint32_t fault_address;
	};
	union{
		uint32_t fsr;
		uint32_t fault_status;
	};
	uint32_t vector;
	uint64_t vfp[32];
	uint32_t fpscr;
	uint32_t _reserved[3];
};
#define HAVE_cpu_context_arm

_Static_assert(sizeof(cpu_context_arm)==0x160,"cpu_context_arm size mismatch");
#if defined(offsetof)
_Static_assert(offsetof(cpu_context_arm,gregs)==0x00,"cpu_context_arm.gregs offset mismatch");
_Static_assert(offsetof(cpu_context_arm,r11)==0x2c,"cpu_context_arm.r11 offset mismatch");
_Static_assert(offsetof(cpu_context_arm,sp)==0x34,"cpu_context_arm.sp offset mismatch");
_Static_assert(offsetof(cpu_context_arm,lr)==0x38,"cpu_context_arm.lr offset mismatch");
_Static_assert(offsetof(cpu_context_arm,pc)==0x3c,"cpu_context_arm.pc offset mismatch");
_Static_assert(offsetof(cpu_context_arm,cpsr)==0x40,"cpu_context_arm.cpsr offset mismatch");
_Static_assert(offsetof(cpu_context_arm,far)==0x44,"cpu_context_arm.far offset mismatch");
_Static_assert(offsetof(cpu_context_arm,fsr)==0x48,"cpu_context_arm.fsr offset mismatch");
_Static_assert(offsetof(cpu_context_arm,vector)==0x4c,"cpu_context_arm.vector offset mismatch");
_Static_assert(offsetof(cpu_context_arm,vfp)==0x50,"cpu_context_arm.vfp offset mismatch");
_Static_assert(offsetof(cpu_context_arm,fpscr)==0x150,"cpu_context_arm.fpscr offset mismatch");
#endif
#endif
#endif
#endif
