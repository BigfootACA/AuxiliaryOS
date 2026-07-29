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
 * checked against offsetof() in include/kernel/context.h.
 */
#define CTX_OFF_ARM64  0x10
#define CTX_OFF_X(_n)  (CTX_OFF_ARM64+((_n)*8))
#define CTX_OFF_SP     (CTX_OFF_ARM64+0xF8)
#define CTX_OFF_Q(_n)  (CTX_OFF_ARM64+0x100+((_n)*16))
#define CTX_OFF_ELR    (CTX_OFF_ARM64+0x300)
#define CTX_OFF_SPSR   (CTX_OFF_ARM64+0x308)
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
#if defined(HAVE_uint64_t)&&defined(static_assert)
struct cpu_context_aarch64{
	union{
		struct{
			uint64_t x0,x1,x2,x3,x4;
			uint64_t x5,x6,x7,x8,x9;
			uint64_t x10,x11,x12,x13,x14;
			uint64_t x15,x16,x17,x18,x19;
			uint64_t x20,x21,x22,x23,x24;
			uint64_t x25,x26,x27,x28;
			union{
				uint64_t fp,x29;
				#if defined(HAVE_stack_frame)
				stack_frame*frame;
				#endif
			};
			union{
				uint64_t lr,x30;
				void*lr_ptr;
			};
		};
		uint64_t gregs[31];
	};
	uint64_t sp;
	union{
		struct{
			uint64_t v0[2],v1[2],v2[2],v3[2],v4[2];
			uint64_t v5[2],v6[2],v7[2],v8[2],v9[2];
			uint64_t v10[2],v11[2],v12[2],v13[2],v14[2];
			uint64_t v15[2],v16[2],v17[2],v18[2],v19[2];
			uint64_t v20[2],v21[2],v22[2],v23[2],v24[2];
			uint64_t v25[2],v26[2],v27[2],v28[2],v29[2];
			uint64_t v30[2],v31[2];
		};
		uint64_t vregs[64];
	};
	union{
		uint64_t elr;
		void*elr_ptr;
	};
	uint64_t spsr;
	uint64_t fpsr;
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
static_assert(sizeof(cpu_context_aarch64)==816,"cpu_context_aarch64 size mismatch");
#if defined(offsetof)
static_assert(offsetof(cpu_context_aarch64,gregs)==0x00,"cpu_context_aarch64.gregs offset mismatch");
static_assert(offsetof(cpu_context_aarch64,sp)==0xF8,"cpu_context_aarch64.sp offset mismatch");
static_assert(offsetof(cpu_context_aarch64,vregs)==0x100,"cpu_context_aarch64.vregs offset mismatch");
static_assert(offsetof(cpu_context_aarch64,elr)==0x300,"cpu_context_aarch64.elr offset mismatch");
static_assert(offsetof(cpu_context_aarch64,daif)==0x328,"cpu_context_aarch64.daif offset mismatch");
#endif
#endif
#endif
#endif
