/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef ARCH_ARM64_NATIVE_VIRT_H
#define ARCH_ARM64_NATIVE_VIRT_H

#include<kernel/virt/engine.h>
#include<arch/arm64/native-context.h>
#include<arch/arm64/native-lower.h>

typedef struct arm64_native_vm arm64_native_vm;
typedef struct arm64_native_vcpu arm64_native_vcpu;

#define ARM64_NATIVE_MAX_VCPUS 512
#define ARM64_NATIVE_MAX_BUDGET_US 10000
#define ARM64_NATIVE_PSTATE_EL0 0
#define ARM64_NATIVE_PSTATE_EL1T 4
#define ARM64_NATIVE_PSTATE_EL1H 5

typedef enum arm64_native_sysreg{
	NATIVE_ACTLR,
	NATIVE_CPACR,
	NATIVE_CONTEXTIDR,
	NATIVE_CSSELR,
	NATIVE_MAIR,
	NATIVE_AMAIR,
	NATIVE_VBAR,
	NATIVE_ELR,
	NATIVE_SPSR,
	NATIVE_ESR,
	NATIVE_FAR,
	NATIVE_PAR,
	NATIVE_AFSR0,
	NATIVE_AFSR1,
	NATIVE_TPIDR0,
	NATIVE_TPIDRRO,
	NATIVE_TPIDR1,
	NATIVE_CNTKCTL,
	NATIVE_CNTP_CTL,
	NATIVE_CNTP_CVAL,
	NATIVE_CNTV_CTL,
	NATIVE_CNTV_CVAL,
	NATIVE_TTBR0,
	NATIVE_TTBR1,
	NATIVE_TCR,
	NATIVE_SCTLR,
	NATIVE_ZCR,
	NATIVE_SMCR,
	NATIVE_TPIDR2,
	NATIVE_GCR,
	NATIVE_RGSR,
	NATIVE_TFSR,
	NATIVE_TFSRE0,
	NATIVE_SCXTNUM,
	NATIVE_MPIDR,
	NATIVE_SYSREG_COUNT,
}arm64_native_sysreg;

typedef enum arm64_native_exit_reason{
	NATIVE_EXIT_NONE,
	NATIVE_EXIT_HVC,
	NATIVE_EXIT_SMC,
	NATIVE_EXIT_MMIO,
	NATIVE_EXIT_SYSREG,
	NATIVE_EXIT_WFI,
	NATIVE_EXIT_WFE,
	NATIVE_EXIT_INTERRUPT,
	NATIVE_EXIT_TIMESLICE,
	NATIVE_EXIT_FAULT,
	NATIVE_EXIT_CANCELLED,
	NATIVE_EXIT_INTERNAL,
	NATIVE_EXIT_ERET,
}arm64_native_exit_reason;

typedef struct arm64_native_state{
	uint64_t x[31];
	uint64_t sp_el0;
	uint64_t sp_el1;
	uint64_t pc;
	uint64_t pstate;
	uint64_t sys[NATIVE_SYSREG_COUNT];
	uint64_t cntvoff;
	union{
		uint64_t reserved_align;
		/* Private virtual EL2 bank when NV_REGISTERS is enabled. The old
		 * alignment slot and complete native state layout stay unchanged. */
		uint64_t tpidr_el2;
	};
	uint64_t q[32][2];
	uint32_t fpsr;
	uint32_t fpcr;
	uint64_t cntpoff;
}arm64_native_state;

typedef struct arm64_native_exit{
	arm64_native_exit_reason reason;
	uint64_t esr;
	uint64_t far;
	uint64_t hpfar;
	uint64_t vector;
}arm64_native_exit;

/* Native nVHE execution primitive. Guest RAM is an owned immutable Stage-2
 * view; no EFI services or user-facing KVM capabilities are implied. */
extern arm64_native_vm*arm64_native_vm_create(virt_memory_view*memory);
extern int arm64_native_probe(unsigned*ipa_bits);
/* Software-trapped FEAT_NV/NV2 control set on the actual current PE,
 * with matching support in its installed monitor interface.
 * This does not advertise complete nested KVM or virtual EL2 banks. */
extern bool arm64_native_has_nv_el2(void);
/* FGT fault-bank traps need a usable secure-firmware grant as well as CPU
 * support. Currently advertised only when EL3 is absent. */
extern bool arm64_native_has_nv_fault_traps(void);
/* EBUSY leaves the existing view intact while any native entry is active. */
extern int arm64_native_vm_replace_memory(arm64_native_vm*vm,virt_memory_view*memory);
extern int arm64_native_vm_invalidate(arm64_native_vm*vm);
extern arm64_native_vm*arm64_native_vm_ref(arm64_native_vm*vm);
extern void arm64_native_vm_unref(arm64_native_vm*vm);
extern arm64_native_vcpu*arm64_native_vcpu_create(arm64_native_vm*vm,unsigned id);
extern arm64_native_vcpu*arm64_native_vcpu_ref(arm64_native_vcpu*vcpu);
extern void arm64_native_vcpu_unref(arm64_native_vcpu*vcpu);
extern int arm64_native_vcpu_get_state(arm64_native_vcpu*vcpu,arm64_native_state*state);
extern int arm64_native_vcpu_set_state(arm64_native_vcpu*vcpu,const arm64_native_state*state);
extern int arm64_native_vcpu_get_state_group(arm64_native_vcpu*vcpu,virt_state_group group,void*state,size_t size);
extern int arm64_native_vcpu_set_state_group(arm64_native_vcpu*vcpu,virt_state_group group,const void*state,size_t size);
extern int arm64_native_vcpu_run(arm64_native_vcpu*vcpu,unsigned budget_us,arm64_native_exit*exit);
extern int arm64_native_vcpu_run_flags(arm64_native_vcpu*vcpu,unsigned budget_us,unsigned flags,arm64_native_exit*exit);
extern void arm64_native_vcpu_stop(arm64_native_vcpu*vcpu);
extern int arm64_native_vcpu_set_interrupt(arm64_native_vcpu*vcpu,virt_cpu_line line,bool asserted);

#endif
