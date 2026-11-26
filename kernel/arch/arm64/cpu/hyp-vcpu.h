/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef ARM64_HYP_VCPU_CONTEXT_H
#define ARM64_HYP_VCPU_CONTEXT_H
#include<arch/arm64/native-debug.h>

#define NATIVE_VCPU_MAGIC 0x4158564350553031
#define NATIVE_VCPU_SIZE 0x4000
#define NATIVE_VCPU_GUEST 0x400
#define NATIVE_VCPU_HOST 0xa00
#define NATIVE_VCPU_HOST_SVE 0x1000
#define NATIVE_VCPU_HOST_SVE_SIZE 0x2300
#define NATIVE_VCPU_GUEST_DEBUG 0x3300
#define NATIVE_VCPU_HOST_DEBUG 0x3510
#define NATIVE_DEBUG_SIZE 0x210
#define NDEBUG_ID 0
#define NDEBUG_MDSCR 8
#define NDEBUG_BP 0x10
#define NDEBUG_WP 0x110
#define NATIVE_VCPU_GUEST_ACTIVE_BIT 63

#define NCTX_MAGIC 0x00
#define NCTX_SIZE 0x08
#define NCTX_ROOT 0x10
#define NCTX_VTCR 0x18
#define NCTX_VMID 0x20
#define NCTX_ID 0x28
#define NCTX_BUDGET 0x30
#define NCTX_EXIT 0x38
#define NCTX_ESR 0x40
#define NCTX_FAR 0x48
#define NCTX_HPFAR 0x50
#define NCTX_VECTOR 0x58
#define NCTX_FEATURES 0x60
#define NCTX_INTERRUPTS 0x68
#define NCTX_RUN_FLAGS 0x70
#define NCTX_VBAR_RESTORE 0x78
#define NCTX_ASSIST_DEADLINE 0x80
#define NCTX_DEBUG_OS_LOCK 0x88
#define NASSIST_UNHANDLED 0
#define NASSIST_COMPLETED 1
#define NASSIST_EXPIRED 2
#define NCTX_HYP 0x100
#define NCTX_NV_CONTEXT 0x200
#define NCTX_NV_HCR (NCTX_NV_CONTEXT+0x00)
#define NCTX_NV_SP1 (NCTX_NV_CONTEXT+0x08)
#define NCTX_NV_ELR (NCTX_NV_CONTEXT+0x10)
#define NCTX_NV_SPSR (NCTX_NV_CONTEXT+0x18)
#define NCTX_NV_ESR (NCTX_NV_CONTEXT+0x20)
#define NCTX_NV_FAR (NCTX_NV_CONTEXT+0x28)
#define NCTX_NV_LOWER 0x230
#define NCTX_LOWER_SCTLR (NCTX_NV_LOWER+0x00)
#define NCTX_LOWER_TTBR0 (NCTX_NV_LOWER+0x08)
#define NCTX_LOWER_TTBR1 (NCTX_NV_LOWER+0x10)
#define NCTX_LOWER_TCR (NCTX_NV_LOWER+0x18)
#define NCTX_LOWER_MAIR (NCTX_NV_LOWER+0x20)
#define NATIVE_LOWER_SCTLR_RES1 0x180
#define NATIVE_NV_HCR_RW 0x80000000
#define NATIVE_NV_HCR_TGE 0x08000000
#define NATIVE_NV_HCR_ALLOWED (NATIVE_NV_HCR_RW|NATIVE_NV_HCR_TGE)

#define NBANK_X(_n) ((_n)*8)
#define NBANK_SP0 0xf8
#define NBANK_SP1 0x100
#define NBANK_PC 0x108
#define NBANK_PSTATE 0x110
#define NBANK_SYS 0x118
#define NBANK_SYSREG(_n) (NBANK_SYS+(_n)*8)
#define NBANK_Q 0x240
#define NBANK_CNTVOFF 0x230
#define NBANK_TPIDR_EL2 0x238
#define NBANK_CNTPOFF 0x448
#define NBANK_FPSR 0x440
#define NBANK_FPCR 0x444
#define NBANK_SIZE 0x450

#define NHYP_HCR 0
#define NHYP_CPTR 1
#define NHYP_MDCR 2
#define NHYP_VTTBR 3
#define NHYP_VTCR 4
#define NHYP_CNTHCTL 5
#define NHYP_CNTVOFF 6
#define NHYP_VPIDR 7
#define NHYP_VMPIDR 8
#define NHYP_ICH_HCR 9
#define NHYP_ICH_VMCR 10
#define NHYP_ICC_SRE 11
#define NHYP_CNTHP_CTL 12
#define NHYP_CNTHP_CVAL 13
#define NHYP_HCRX 14
#define NHYP_SCTLR 15
#define NHYP_TPIDR 16
#define NHYP_SVE_VL 17
#define NHYP_HSTR 18
#define NHYP_FPMR 19
#define NHYP_MDSCR 20
#define NHYP_HFGRTR 21
#define NHYP_HFGWTR 22
#define NHYP_PMUSER 23
#define NHYP_PMSELR 24
#define NHYP_PMU 25
#define NHYP_VALUE(_n) (NCTX_HYP+(_n)*8)

#define NFEAT_SVE (1<<0)
#define NFEAT_SME (1<<1)
#define NFEAT_HCX (1<<2)
#define NFEAT_GICV3 (1<<3)
#define NFEAT_MTE (1<<4)
#define NFEAT_SCXT (1<<5)
#define NFEAT_FPMR (1<<6)
#define NFEAT_EMUL_PTIMER (1<<7)
#define NFEAT_NV_FAULT_TRAPS (1<<8)

#define NRUN_UNCHANGED_TRANSLATION_WRITES (1<<0)
#define NRUN_NV_EL2 (1<<1)
#define NRUN_NV_EL2_BIT 1
#define NRUN_NV_FAULT_TRAPS (1<<2)
#define NRUN_NV_FAULT_TRAPS_BIT 2
#define NRUN_NV_AT (1<<3)
#define NRUN_NV_AT_BIT 3
#define NRUN_NV_REGISTERS (1<<4)
#define NRUN_NV_REGISTERS_BIT 4
#define NRUN_NV_SCTLR_WRITES (1<<5)
#define NRUN_NV_SCTLR_WRITES_BIT 5
#define NRUN_NV_ZERO_VBAR (1<<6)
#define NRUN_NV_ZERO_VBAR_BIT 6
#define NRUN_NV_RESTORE_VBAR (1<<7)
#define NRUN_NV_RESTORE_VBAR_BIT 7
#define NRUN_NV_AT_TRANSLATION_FAULTS (1<<8)
#define NRUN_NV_AT_TRANSLATION_FAULTS_BIT 8
#define NRUN_NV_CONTEXT (1<<9)
#define NRUN_NV_CONTEXT_BIT 9
#define NRUN_NV_LOWER_CONTROLS (1<<10)
#define NRUN_NV_LOWER_CONTROLS_BIT 10
#define NRUN_NV_LOWER_WRITES (1<<11)
#define NRUN_NV_LOWER_WRITES_BIT 11
#define NRUN_NATIVE_POU (1<<12)
#define NRUN_NATIVE_POU_BIT 12
#define NRUN_ALL (NRUN_UNCHANGED_TRANSLATION_WRITES|NRUN_NV_EL2|NRUN_NV_FAULT_TRAPS|NRUN_NV_AT| \
	NRUN_NV_REGISTERS|NRUN_NV_SCTLR_WRITES|NRUN_NV_ZERO_VBAR|NRUN_NV_RESTORE_VBAR|NRUN_NV_AT_TRANSLATION_FAULTS| \
	NRUN_NV_CONTEXT|NRUN_NV_LOWER_CONTROLS|NRUN_NV_LOWER_WRITES|NRUN_NATIVE_POU)
#define NATIVE_AT_EL2_ISS ((1<<20)|(4<<14)|(7<<10)|(8<<1))
#define NATIVE_PAR_TRANSLATION_CLASS 4
#define NATIVE_PAR_UNSUPPORTED_FAULT_FIELDS 0x0000fffffffff780
#define NATIVE_NV_SCTLR_ISS ((3<<20)|(4<<14)|(1<<10))
#define NATIVE_NV_VBAR_ISS ((3<<20)|(4<<14)|(12<<10))
#define NATIVE_NV_TPIDR_ISS ((3<<20)|(4<<14)|(13<<10)|(2<<17))
#define NATIVE_NV_SCTLR_COMMON 0x8100f
#define NATIVE_NV_SCTLR_EL1_RES1 0x30d00980
#define NATIVE_NV_SCTLR_EL2_RES1 0x30c50830
#define NID_MMFR2_NV_SHIFT 24
#define NID_MMFR2_NV_BASE 1
#define NID_MMFR2_NV2 2
#define NID_MMFR0_FGT_SHIFT 56
#define NID_MMFR0_FGT_BASE 1
#define NID_MMFR0_FGT2 2
#define NID_PFR0_EL3_SHIFT 12
#define NFGT_ESR (1<<16)
#define NFGT_FAR (1<<17)
#define NFGT_FAULTS (NFGT_ESR|NFGT_FAR)

/* Assembly-visible indexes, checked against the public state declaration. */
#define NSYS_ACTLR 0
#define NSYS_CPACR 1
#define NSYS_CONTEXTIDR 2
#define NSYS_CSSELR 3
#define NSYS_MAIR 4
#define NSYS_AMAIR 5
#define NSYS_VBAR 6
#define NSYS_ELR 7
#define NSYS_SPSR 8
#define NSYS_ESR 9
#define NSYS_FAR 10
#define NSYS_PAR 11
#define NSYS_AFSR0 12
#define NSYS_AFSR1 13
#define NSYS_TPIDR0 14
#define NSYS_TPIDRRO 15
#define NSYS_TPIDR1 16
#define NSYS_CNTKCTL 17
#define NSYS_CNTP_CTL 18
#define NSYS_CNTP_CVAL 19
#define NSYS_CNTV_CTL 20
#define NSYS_CNTV_CVAL 21
#define NSYS_TTBR0 22
#define NSYS_TTBR1 23
#define NSYS_TCR 24
#define NSYS_SCTLR 25
#define NSYS_ZCR 26
#define NSYS_SMCR 27
#define NSYS_TPIDR2 28
#define NSYS_GCR 29
#define NSYS_RGSR 30
#define NSYS_TFSR 31
#define NSYS_TFSRE0 32
#define NSYS_SCXTNUM 33
#define NSYS_MPIDR 34

#define NEXIT_NONE 0
#define NEXIT_HVC 1
#define NEXIT_SMC 2
#define NEXIT_MMIO 3
#define NEXIT_SYSREG 4
#define NEXIT_WFI 5
#define NEXIT_WFE 6
#define NEXIT_INTERRUPT 7
#define NEXIT_TIMESLICE 8
#define NEXIT_FAULT 9
#define NEXIT_CANCELLED 10
#define NEXIT_INTERNAL 11
#define NEXIT_ERET 12

#ifndef _ASM_FILE
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<arch/arm64/native-virt.h>
#include<kernel/mm/arm64-stage1.h>

typedef enum native_assist_result{
	NATIVE_ASSIST_UNHANDLED,
	NATIVE_ASSIST_COMPLETED,
	NATIVE_ASSIST_EXPIRED,
}native_assist_result;

typedef struct native_vcpu_context{
	uint64_t magic;
	uint64_t size;
	uint64_t root;
	uint64_t vtcr;
	uint64_t vmid;
	uint64_t id;
	uint64_t budget;
	uint64_t exit;
	uint64_t esr;
	uint64_t far;
	uint64_t hpfar;
	uint64_t vector;
	uint64_t features;
	uint64_t interrupts;
	uint64_t run_flags;
	uint64_t vbar_restore;
	uint64_t assisted_deadline;
	uint64_t debug_os_lock;
	uint8_t reserved_hyp[0x70];
	uint64_t hyp[32];
	arm64_native_nv_context nv;
	arm64_native_nv_lower lower;
	uint8_t reserved_guest[0x200-sizeof(arm64_native_nv_context)-sizeof(arm64_native_nv_lower)];
	arm64_native_state guest;
	uint8_t reserved_host[NATIVE_VCPU_HOST-NATIVE_VCPU_GUEST-NBANK_SIZE];
	arm64_native_state host;
	uint8_t reserved_sve[NATIVE_VCPU_HOST_SVE-NATIVE_VCPU_HOST-NBANK_SIZE];
	uint8_t host_sve[NATIVE_VCPU_HOST_SVE_SIZE];
	arm64_native_debug guest_debug;
	arm64_native_debug host_debug;
	uint8_t reserved_end[NATIVE_VCPU_SIZE-NATIVE_VCPU_HOST_DEBUG-NATIVE_DEBUG_SIZE];
}native_vcpu_context;

#define NATIVE_OFFSET_CHECK(_member,_offset) static_assert(offsetof(native_vcpu_context,_member)==(_offset),"native " #_member " offset")
NATIVE_OFFSET_CHECK(magic,NCTX_MAGIC);
NATIVE_OFFSET_CHECK(size,NCTX_SIZE);
NATIVE_OFFSET_CHECK(root,NCTX_ROOT);
NATIVE_OFFSET_CHECK(vtcr,NCTX_VTCR);
NATIVE_OFFSET_CHECK(vmid,NCTX_VMID);
NATIVE_OFFSET_CHECK(id,NCTX_ID);
NATIVE_OFFSET_CHECK(budget,NCTX_BUDGET);
NATIVE_OFFSET_CHECK(exit,NCTX_EXIT);
NATIVE_OFFSET_CHECK(esr,NCTX_ESR);
NATIVE_OFFSET_CHECK(far,NCTX_FAR);
NATIVE_OFFSET_CHECK(hpfar,NCTX_HPFAR);
NATIVE_OFFSET_CHECK(vector,NCTX_VECTOR);
NATIVE_OFFSET_CHECK(features,NCTX_FEATURES);
NATIVE_OFFSET_CHECK(interrupts,NCTX_INTERRUPTS);
NATIVE_OFFSET_CHECK(run_flags,NCTX_RUN_FLAGS);
NATIVE_OFFSET_CHECK(vbar_restore,NCTX_VBAR_RESTORE);
NATIVE_OFFSET_CHECK(assisted_deadline,NCTX_ASSIST_DEADLINE);
NATIVE_OFFSET_CHECK(debug_os_lock,NCTX_DEBUG_OS_LOCK);
NATIVE_OFFSET_CHECK(hyp,NCTX_HYP);
NATIVE_OFFSET_CHECK(nv,NCTX_NV_CONTEXT);
NATIVE_OFFSET_CHECK(nv.hcr,NCTX_NV_HCR);
NATIVE_OFFSET_CHECK(nv.sp_el1,NCTX_NV_SP1);
NATIVE_OFFSET_CHECK(nv.elr,NCTX_NV_ELR);
NATIVE_OFFSET_CHECK(nv.spsr,NCTX_NV_SPSR);
NATIVE_OFFSET_CHECK(nv.esr,NCTX_NV_ESR);
NATIVE_OFFSET_CHECK(nv.far,NCTX_NV_FAR);
NATIVE_OFFSET_CHECK(lower,NCTX_NV_LOWER);
NATIVE_OFFSET_CHECK(lower.sctlr,NCTX_LOWER_SCTLR);
NATIVE_OFFSET_CHECK(lower.ttbr0,NCTX_LOWER_TTBR0);
NATIVE_OFFSET_CHECK(lower.ttbr1,NCTX_LOWER_TTBR1);
NATIVE_OFFSET_CHECK(lower.tcr,NCTX_LOWER_TCR);
NATIVE_OFFSET_CHECK(lower.mair,NCTX_LOWER_MAIR);
NATIVE_OFFSET_CHECK(guest,NATIVE_VCPU_GUEST);
NATIVE_OFFSET_CHECK(host,NATIVE_VCPU_HOST);
NATIVE_OFFSET_CHECK(host_sve,NATIVE_VCPU_HOST_SVE);
NATIVE_OFFSET_CHECK(guest_debug,NATIVE_VCPU_GUEST_DEBUG);
NATIVE_OFFSET_CHECK(host_debug,NATIVE_VCPU_HOST_DEBUG);
#undef NATIVE_OFFSET_CHECK
static_assert(sizeof(native_vcpu_context)==NATIVE_VCPU_SIZE,"native context size");
static_assert(sizeof(arm64_native_debug)==NATIVE_DEBUG_SIZE,"native debug size");
static_assert(offsetof(arm64_native_debug,id)==NDEBUG_ID,"native debug ID");
static_assert(offsetof(arm64_native_debug,mdscr)==NDEBUG_MDSCR,"native debug controls");
static_assert(offsetof(arm64_native_debug,breakpoints)==NDEBUG_BP,"native breakpoint bank");
static_assert(offsetof(arm64_native_debug,watchpoints)==NDEBUG_WP,"native watchpoint bank");
static_assert(NATIVE_ASSIST_UNHANDLED==NASSIST_UNHANDLED&&NATIVE_ASSIST_COMPLETED==NASSIST_COMPLETED,"native assistance result ABI");
static_assert(NATIVE_ASSIST_EXPIRED==NASSIST_EXPIRED,"native expired assistance result ABI");
static_assert(sizeof(arm64_native_state)==NBANK_SIZE,"native bank size");
static_assert(offsetof(arm64_native_state,sp_el0)==NBANK_SP0,"native SP0 offset");
static_assert(offsetof(arm64_native_state,sp_el1)==NBANK_SP1,"native SP1 offset");
static_assert(offsetof(arm64_native_state,pc)==NBANK_PC,"native PC offset");
static_assert(offsetof(arm64_native_state,pstate)==NBANK_PSTATE,"native PSTATE offset");
static_assert(offsetof(arm64_native_state,sys)==NBANK_SYS,"native sysreg offset");
static_assert(offsetof(arm64_native_state,q)==NBANK_Q,"native SIMD offset");
static_assert(offsetof(arm64_native_state,cntvoff)==NBANK_CNTVOFF,"native virtual counter offset");
static_assert(offsetof(arm64_native_state,tpidr_el2)==NBANK_TPIDR_EL2,"native virtual EL2 thread register offset");
static_assert(offsetof(arm64_native_state,cntpoff)==NBANK_CNTPOFF,"native physical counter offset");
static_assert(offsetof(arm64_native_state,fpsr)==NBANK_FPSR,"native FPSR offset");
static_assert(offsetof(arm64_native_state,fpcr)==NBANK_FPCR,"native FPCR offset");
static_assert(NATIVE_SYSREG_COUNT==35&&NATIVE_MPIDR==NSYS_MPIDR,"native sysreg indexes");
static_assert(NATIVE_EXIT_INTERNAL==NEXIT_INTERNAL&&NATIVE_EXIT_TIMESLICE==NEXIT_TIMESLICE,"native exit indexes");
static_assert(NATIVE_EXIT_ERET==NEXIT_ERET,"native ERET exit index");
static_assert(VIRT_RUN_UNCHANGED_TRANSLATION_WRITES==NRUN_UNCHANGED_TRANSLATION_WRITES,"native run policy");
static_assert(VIRT_RUN_ARM64_NV_EL2==NRUN_NV_EL2,"native virtual EL2 policy");
static_assert(VIRT_RUN_ARM64_NV_FAULT_TRAPS==NRUN_NV_FAULT_TRAPS,"native virtual EL2 fault traps");
static_assert(VIRT_RUN_ARM64_NV_AT==NRUN_NV_AT,"native virtual EL2 address translation");
static_assert(VIRT_RUN_ARM64_NV_REGISTERS==NRUN_NV_REGISTERS,"native virtual EL2 register assistance");
static_assert(VIRT_RUN_ARM64_NV_SCTLR_WRITES==NRUN_NV_SCTLR_WRITES,"native virtual EL2 unchanged SCTLR writes");
static_assert(VIRT_RUN_ARM64_NV_ZERO_VBAR==NRUN_NV_ZERO_VBAR,"native virtual EL2 zero vector writes");
static_assert(VIRT_RUN_ARM64_NV_RESTORE_VBAR==NRUN_NV_RESTORE_VBAR,"native virtual EL2 leased vector restoration");
static_assert(VIRT_RUN_ARM64_NV_AT_TRANSLATION_FAULTS==NRUN_NV_AT_TRANSLATION_FAULTS,"native local S1 translation faults");
static_assert(VIRT_RUN_ARM64_NV_CONTEXT==NRUN_NV_CONTEXT,"native private NV context policy");
static_assert(VIRT_RUN_ARM64_NV_LOWER_CONTROLS==NRUN_NV_LOWER_CONTROLS,"native inactive lower snapshot policy");
static_assert(VIRT_RUN_ARM64_NV_LOWER_WRITES==NRUN_NV_LOWER_WRITES,"native inactive lower write policy");
static_assert(VIRT_RUN_ARM64_NATIVE_POU==NRUN_NATIVE_POU,"native PoU policy");
static_assert(NATIVE_LOWER_SCTLR_RES1==ARM64_STAGE1_SCTLR_NO_AA32_EL0_RES1,"inactive AArch64 SCTLR normalization");
static_assert(sizeof(arm64_native_nv_lower)==0x28,"native optional lower snapshot layout");
static_assert(ARM64_NV_CONTEXT_HCR_RW==NATIVE_NV_HCR_RW&&ARM64_NV_CONTEXT_HCR_TGE==NATIVE_NV_HCR_TGE,"native private HCR bits");
static_assert(sizeof(arm64_native_nv_context)==0x30,"native optional NV context layout");
static_assert(
	NATIVE_NV_SCTLR_COMMON==(ARM64_STAGE1_SCTLR_M|ARM64_STAGE1_SCTLR_A|ARM64_STAGE1_SCTLR_C|
		ARM64_STAGE1_SCTLR_SA|ARM64_STAGE1_SCTLR_I|ARM64_STAGE1_SCTLR_WXN),"NV SCTLR common fields"
);
static_assert(
	NATIVE_NV_SCTLR_EL1_RES1==(ARM64_STAGE1_SCTLR_RES1|ARM64_STAGE1_SCTLR_NO_AA32_EL0_RES1),"NV physical SCTLR fixed fields"
);
static_assert(NATIVE_NV_SCTLR_EL2_RES1==ARM64_STAGE1_SCTLR_EL2_RES1,"NV canonical SCTLR fixed fields");
#endif
#endif
