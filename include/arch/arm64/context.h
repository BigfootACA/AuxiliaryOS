/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 CPU running context
 *
 */

#ifndef _AARCH64_CONTEXT_H
#define _AARCH64_CONTEXT_H

/*
 * Byte offsets into cpu_context (not cpu_context_aarch64) so that assembly
 * can reach the register save area directly. cpu_context puts arch and size
 * in front of the arch specific union, hence the 0x10 base. Every value is
 * checked against offsetof() in include/kernel/task/context.h.
 */
#define CTX_OFF_ARM64  0x10
#define CTX_OFF_X(_n)  (CTX_OFF_ARM64+((_n)*8))
#define CTX_OFF_SP     (CTX_OFF_ARM64+0xF8)
#define CTX_OFF_Q(_n)  (CTX_OFF_ARM64+0x100+((_n)*16))
#define CTX_OFF_ELR    (CTX_OFF_ARM64+0x300)
#define CTX_OFF_SPSR   (CTX_OFF_ARM64+0x308)
#define CTX_OFF_FPSR   (CTX_OFF_ARM64+0x310)
#define CTX_OFF_FPCR   (CTX_OFF_ARM64+0x314)
#define CTX_OFF_DAIF   (CTX_OFF_ARM64+0x328)

#ifndef _ASM_FILE
typedef struct cpu_context_aarch64 cpu_context_arm64;
typedef struct cpu_context_aarch64 cpu_context_aarch64;
typedef struct stack_frame stack_frame;
#if defined(HAVE_uintn_t)
struct stack_frame{
	union{
		void*ptr;
		uintn_t val;
		stack_frame*frame;
	}next;
	union{
		void*ptr;
		uintn_t val;
	}addr;
};
#define HAVE_stack_frame
#endif
#if defined(HAVE_uint32_t)&&defined(HAVE_uint64_t)
struct cpu_context_aarch64{
	union{
		struct{
				uint64_t x0;
				uint64_t x1;
				uint64_t x2;
				uint64_t x3;
				uint64_t x4;
				uint64_t x5;
				uint64_t x6;
				uint64_t x7;
				uint64_t x8;
				uint64_t x9;
				uint64_t x10;
				uint64_t x11;
				uint64_t x12;
				uint64_t x13;
				uint64_t x14;
				uint64_t x15;
				uint64_t x16;
				uint64_t x17;
				uint64_t x18;
				uint64_t x19;
				uint64_t x20;
				uint64_t x21;
				uint64_t x22;
				uint64_t x23;
				uint64_t x24;
				uint64_t x25;
				uint64_t x26;
				uint64_t x27;
				uint64_t x28;
				union{
					uint64_t fp;
					uint64_t x29;
				#if defined(HAVE_stack_frame)
				stack_frame*frame;
				#endif
			};
				union{
					uint64_t lr;
					uint64_t x30;
				void*lr_ptr;
			};
		};
		uint64_t gregs[31];
	};
	uint64_t sp;
	union{
		struct{
				uint64_t v0[2];
				uint64_t v1[2];
				uint64_t v2[2];
				uint64_t v3[2];
				uint64_t v4[2];
				uint64_t v5[2];
				uint64_t v6[2];
				uint64_t v7[2];
				uint64_t v8[2];
				uint64_t v9[2];
				uint64_t v10[2];
				uint64_t v11[2];
				uint64_t v12[2];
				uint64_t v13[2];
				uint64_t v14[2];
				uint64_t v15[2];
				uint64_t v16[2];
				uint64_t v17[2];
				uint64_t v18[2];
				uint64_t v19[2];
				uint64_t v20[2];
				uint64_t v21[2];
				uint64_t v22[2];
				uint64_t v23[2];
				uint64_t v24[2];
				uint64_t v25[2];
				uint64_t v26[2];
				uint64_t v27[2];
				uint64_t v28[2];
				uint64_t v29[2];
				uint64_t v30[2];
				uint64_t v31[2];
		};
		uint64_t vregs[64];
	};
	union{
		uint64_t elr;
		void*elr_ptr;
	};
	uint64_t spsr;
	uint32_t fpsr;
	uint32_t fpcr;
	union{
		uint64_t esr;
		#if defined(HAVE_esr_data)
		esr_data esr_data;
		#endif
	};
	union{
		uint64_t far;
		void*far_ptr;
	};
	uint64_t daif;
};
#define HAVE_cpu_context_aarch64
_Static_assert(sizeof(cpu_context_aarch64)==816,"cpu_context_aarch64 size mismatch");
#if defined(offsetof)
_Static_assert(offsetof(cpu_context_aarch64,gregs)==0x00,"cpu_context_aarch64.gregs offset mismatch");
_Static_assert(offsetof(cpu_context_aarch64,sp)==0xF8,"cpu_context_aarch64.sp offset mismatch");
_Static_assert(offsetof(cpu_context_aarch64,vregs)==0x100,"cpu_context_aarch64.vregs offset mismatch");
_Static_assert(offsetof(cpu_context_aarch64,elr)==0x300,"cpu_context_aarch64.elr offset mismatch");
_Static_assert(offsetof(cpu_context_aarch64,fpsr)==0x310,"cpu_context_aarch64.fpsr offset mismatch");
_Static_assert(offsetof(cpu_context_aarch64,fpcr)==0x314,"cpu_context_aarch64.fpcr offset mismatch");
_Static_assert(offsetof(cpu_context_aarch64,daif)==0x328,"cpu_context_aarch64.daif offset mismatch");
#endif
#endif
#endif
#endif
