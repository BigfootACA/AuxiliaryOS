/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 EL2 monitor ABI and exception context
 *
 */

#ifndef _INCLUDE_ARCH_ARM64_HYP_H
#define _INCLUDE_ARCH_ARM64_HYP_H

/* hyp_context offsets, shared with the EL2 vector assembly. */
#define HYP_CONTEXT_X(_n)       ((_n)*8)
#define HYP_CONTEXT_SP          0x0F8
#define HYP_CONTEXT_ELR         0x100
#define HYP_CONTEXT_SPSR        0x108
#define HYP_CONTEXT_ESR         0x110
#define HYP_CONTEXT_FAR         0x118
#define HYP_CONTEXT_HPFAR       0x120
#define HYP_CONTEXT_HCR         0x128
#define HYP_CONTEXT_VTTBR       0x130
#define HYP_CONTEXT_MPIDR       0x138
#define HYP_CONTEXT_TYPE        0x140
#define HYP_CONTEXT_RESERVED    0x148
#define HYP_CONTEXT_SIZE        0x150

/* Stable EL1 to EL2 register ABI. x0 is the call ID and x1-x8 are args. */
#define HYP_HVC_IMM             0x4158
#define HYP_ABI_VERSION         0x00010000
#define HYP_FEATURE_CONTEXT     (1<<0)
#define HYP_FEATURE_INFO        (1<<1)
#define HYP_FEATURE_JUMP        (1<<2)
#define HYP_FEATURE_TLBI        (1<<3)
#define HYP_FEATURE_STAGE2_AT   (1<<4)
#define HYP_FEATURE_SCOPED      (1<<5)
#define HYP_FEATURE_STAGE1_AT   (1<<6)
#define HYP_FEATURE_VMID        (1<<7)
#define HYP_FEATURE_VCPU        (1<<8)
#define HYP_FEATURE_TIMER_ACK   (1<<9)
#define HYP_FEATURE_GIC_TRAPS   (1<<10)
#define HYP_FEATURE_NV_EL2      (1<<11)
#define HYP_FEATURE_NV_FAULT_TRAPS (1<<12)
#define HYP_FEATURE_NV_TRANSLATION_READS (1<<13)
#define HYP_FEATURE_NV_AT       (1<<14)
#define HYP_FEATURE_NV_REGISTERS (1<<15)
#define HYP_FEATURE_NV_SCTLR_WRITES (1<<16)
#define HYP_FEATURE_NV_ZERO_VBAR (1<<17)
#define HYP_FEATURE_NV_RESTORE_VBAR (1<<18)
#define HYP_FEATURE_FIXUPS      (1<<19)
#define HYP_FEATURE_NV_AT_TRANSLATION_FAULTS (1<<20)
#define HYP_FEATURE_NV_CONTEXT (1<<21)
#define HYP_FEATURE_NV_LOWER_CONTROLS (1<<22)
#define HYP_FEATURE_NATIVE_POU (1<<23)
#define HYP_FEATURES (HYP_FEATURE_CONTEXT|HYP_FEATURE_INFO|HYP_FEATURE_JUMP|HYP_FEATURE_TLBI|HYP_FEATURE_STAGE2_AT| \
	HYP_FEATURE_SCOPED|HYP_FEATURE_STAGE1_AT|HYP_FEATURE_VMID|HYP_FEATURE_VCPU|HYP_FEATURE_TIMER_ACK| \
	HYP_FEATURE_NV_EL2|HYP_FEATURE_NV_FAULT_TRAPS|HYP_FEATURE_NV_TRANSLATION_READS|HYP_FEATURE_NV_AT|HYP_FEATURE_NV_REGISTERS| \
	HYP_FEATURE_NV_SCTLR_WRITES|HYP_FEATURE_NV_ZERO_VBAR|HYP_FEATURE_NV_RESTORE_VBAR|HYP_FEATURE_FIXUPS| \
	HYP_FEATURE_NV_AT_TRANSLATION_FAULTS|HYP_FEATURE_NV_CONTEXT|HYP_FEATURE_NV_LOWER_CONTROLS|HYP_FEATURE_NATIVE_POU)
#define HYP_SCOPE_CONTEXT_MAX   (64*1024)

#define HYP_CALL_DATA_REQ_ID    0x00
#define HYP_CALL_DATA_REQ_ARG0  0x08
#define HYP_CALL_DATA_REQ_ARG1  0x10
#define HYP_CALL_DATA_REQ_ARG2  0x18
#define HYP_CALL_DATA_REQ_ARG3  0x20
#define HYP_CALL_DATA_REQ_ARG4  0x28
#define HYP_CALL_DATA_REQ_ARG5  0x30
#define HYP_CALL_DATA_REQ_ARG6  0x38
#define HYP_CALL_DATA_REQ_ARG7  0x40
#define HYP_CALL_DATA_RES_ERRNO 0x48
#define HYP_CALL_DATA_RES_ARG0  0x50
#define HYP_CALL_DATA_RES_ARG1  0x58
#define HYP_CALL_DATA_RES_ARG2  0x60
#define HYP_CALL_DATA_RES_ARG3  0x68
#define HYP_CALL_DATA_SIZE      0x70

#define HYP_CALL_ID_NOP         0
#define HYP_CALL_ID_JUMP        1
#define HYP_CALL_ID_JUMP_LIGHT  2
#define HYP_CALL_ID_INFO        3
#define HYP_CALL_ID_TLBI_ALL    4
#define HYP_CALL_ID_STAGE2_AT   5
#define HYP_CALL_ID_SCOPED      6
#define HYP_CALL_ID_STAGE1_AT   7
#define HYP_CALL_ID_TLBI_VMID   8
#define HYP_CALL_ID_VCPU_RUN    9
#define HYP_CALL_ID_TIMER_ACK   10
#define HYP_CALL_ID_GUARDED_READ 11
#define HYP_CALL_ID_LAST        12

#ifndef _ASM_FILE
#include<assert.h>
#include<limits.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>

/* Host-mode requirements decoded from ID_AA64MMFR4_EL1 and MMFR1_EL1. */
#define ARM64_HYP_HOST_E2H0     (1U<<0)
#define ARM64_HYP_HOST_VHE      (1U<<1)

typedef struct hyp_call_data hyp_call_data;
typedef struct hyp_context hyp_context;
typedef struct hyp_info hyp_info;
typedef enum hyp_call_id hyp_call_id;

enum hyp_call_id{
	HYP_CALL_NOP         = HYP_CALL_ID_NOP,
	HYP_CALL_JUMP        = HYP_CALL_ID_JUMP,
	HYP_CALL_JUMP_LIGHT  = HYP_CALL_ID_JUMP_LIGHT,
	HYP_CALL_INFO        = HYP_CALL_ID_INFO,
	HYP_CALL_TLBI_ALL    = HYP_CALL_ID_TLBI_ALL,
	HYP_CALL_STAGE2_AT   = HYP_CALL_ID_STAGE2_AT,
	HYP_CALL_SCOPED      = HYP_CALL_ID_SCOPED,
	HYP_CALL_STAGE1_AT   = HYP_CALL_ID_STAGE1_AT,
	HYP_CALL_TLBI_VMID   = HYP_CALL_ID_TLBI_VMID,
	HYP_CALL_VCPU_RUN    = HYP_CALL_ID_VCPU_RUN,
	HYP_CALL_TIMER_ACK   = HYP_CALL_ID_TIMER_ACK,
	/* Scoped aligned read: arg0=VA; result0=value, or EFAULT with result1
	 * ESR_EL2/result2 FAR_EL2 from the recovered synchronous abort. */
	HYP_CALL_GUARDED_READ = HYP_CALL_ID_GUARDED_READ,
	HYP_CALL_LAST        = HYP_CALL_ID_LAST,
	HYP_CALL_MAX         = UINT64_MAX,
};
#define HAVE_hyp_call_id

struct hyp_context{
	uint64_t x[31];
	uint64_t sp;
	uint64_t elr;
	uint64_t spsr;
	uint64_t esr;
	uint64_t far;
	uint64_t hpfar;
	uint64_t hcr;
	uint64_t vttbr;
	uint64_t mpidr;
	uint64_t type;
	uint64_t reserved;
};
#define HAVE_hyp_context

struct hyp_info{
	uint64_t abi_version;
	uint64_t features;
	uint64_t hcr;
	uint64_t sctlr;
};
#define HAVE_hyp_info

struct hyp_call_data{
	struct{
		hyp_call_id id;
		uint64_t arg[8];
	}req;
	struct{
		int64_t error;
		uint64_t arg0;
		uint64_t arg1;
		uint64_t arg2;
		uint64_t arg3;
	}res;
};
#define HAVE_hyp_call_data

static_assert(offsetof(hyp_context,x[0])==HYP_CONTEXT_X(0),"hyp_context.x0 offset mismatch");
static_assert(offsetof(hyp_context,x[30])==HYP_CONTEXT_X(30),"hyp_context.x30 offset mismatch");
static_assert(offsetof(hyp_context,sp)==HYP_CONTEXT_SP,"hyp_context.sp offset mismatch");
static_assert(offsetof(hyp_context,elr)==HYP_CONTEXT_ELR,"hyp_context.elr offset mismatch");
static_assert(offsetof(hyp_context,spsr)==HYP_CONTEXT_SPSR,"hyp_context.spsr offset mismatch");
static_assert(offsetof(hyp_context,esr)==HYP_CONTEXT_ESR,"hyp_context.esr offset mismatch");
static_assert(offsetof(hyp_context,far)==HYP_CONTEXT_FAR,"hyp_context.far offset mismatch");
static_assert(offsetof(hyp_context,hpfar)==HYP_CONTEXT_HPFAR,"hyp_context.hpfar offset mismatch");
static_assert(offsetof(hyp_context,hcr)==HYP_CONTEXT_HCR,"hyp_context.hcr offset mismatch");
static_assert(offsetof(hyp_context,vttbr)==HYP_CONTEXT_VTTBR,"hyp_context.vttbr offset mismatch");
static_assert(offsetof(hyp_context,mpidr)==HYP_CONTEXT_MPIDR,"hyp_context.mpidr offset mismatch");
static_assert(offsetof(hyp_context,type)==HYP_CONTEXT_TYPE,"hyp_context.type offset mismatch");
static_assert(sizeof(hyp_context)==HYP_CONTEXT_SIZE,"hyp_context size mismatch");

static_assert(offsetof(hyp_call_data,req.id)==HYP_CALL_DATA_REQ_ID,"hyp_call_data.req.id offset mismatch");
static_assert(offsetof(hyp_call_data,req.arg[0])==HYP_CALL_DATA_REQ_ARG0,"hyp_call_data.req.arg0 offset mismatch");
static_assert(offsetof(hyp_call_data,req.arg[1])==HYP_CALL_DATA_REQ_ARG1,"hyp_call_data.req.arg1 offset mismatch");
static_assert(offsetof(hyp_call_data,req.arg[2])==HYP_CALL_DATA_REQ_ARG2,"hyp_call_data.req.arg2 offset mismatch");
static_assert(offsetof(hyp_call_data,req.arg[3])==HYP_CALL_DATA_REQ_ARG3,"hyp_call_data.req.arg3 offset mismatch");
static_assert(offsetof(hyp_call_data,req.arg[4])==HYP_CALL_DATA_REQ_ARG4,"hyp_call_data.req.arg4 offset mismatch");
static_assert(offsetof(hyp_call_data,req.arg[5])==HYP_CALL_DATA_REQ_ARG5,"hyp_call_data.req.arg5 offset mismatch");
static_assert(offsetof(hyp_call_data,req.arg[6])==HYP_CALL_DATA_REQ_ARG6,"hyp_call_data.req.arg6 offset mismatch");
static_assert(offsetof(hyp_call_data,req.arg[7])==HYP_CALL_DATA_REQ_ARG7,"hyp_call_data.req.arg7 offset mismatch");
static_assert(offsetof(hyp_call_data,res.error)==HYP_CALL_DATA_RES_ERRNO,"hyp_call_data.res.error offset mismatch");
static_assert(offsetof(hyp_call_data,res.arg0)==HYP_CALL_DATA_RES_ARG0,"hyp_call_data.res.arg0 offset mismatch");
static_assert(offsetof(hyp_call_data,res.arg1)==HYP_CALL_DATA_RES_ARG1,"hyp_call_data.res.arg1 offset mismatch");
static_assert(offsetof(hyp_call_data,res.arg2)==HYP_CALL_DATA_RES_ARG2,"hyp_call_data.res.arg2 offset mismatch");
static_assert(offsetof(hyp_call_data,res.arg3)==HYP_CALL_DATA_RES_ARG3,"hyp_call_data.res.arg3 offset mismatch");
static_assert(sizeof(hyp_call_data)==HYP_CALL_DATA_SIZE,"hyp_call_data size mismatch");

extern hyp_call_data*hyp_call(hyp_call_data*data);
extern bool hyp_cpu_is_available(void);
extern bool hyp_is_available(void);
extern int hyp_get_info(hyp_info*info);
extern int hyp_tlbi_all(void);
extern uint64_t hyp_get_last_context(hyp_context*context);
/*
 * target is a physical, 4-byte-aligned entry point. The full jump disables
 * the EL1 and EL2 translation regimes, so the payload must already be clean to
 * the point of coherency and must not depend on the caller's virtual stack.
 */
extern int hyp_call_jump(uint64_t target,bool light,uint64_t a0,uint64_t a1,uint64_t a2,uint64_t a3,uint64_t a4,uint64_t a5);
extern int hyp_call_jump_virt(uint64_t virt_target,bool light,uint64_t a0,uint64_t a1,uint64_t a2,uint64_t a3,uint64_t a4,uint64_t a5);
extern uint64_t arm64_hyp_host_flags(uint64_t mmfr4,uint64_t mmfr1);
#ifdef CONFIG_SELFTEST
extern bool arm64_vhe_fdt_disabled(const volatile uint8_t*fdt,uint64_t trusted_size);
#endif
#endif
#endif
