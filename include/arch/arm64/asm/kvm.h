/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef UAPI_ARM64_ASM_KVM_H
#define UAPI_ARM64_ASM_KVM_H

#include<linux/types.h>
#include<asm/ptrace.h>
#include<stddef.h>

#define KVM_SPSR_EL1 0
#define KVM_SPSR_SVC KVM_SPSR_EL1
#define KVM_SPSR_ABT 1
#define KVM_SPSR_UND 2
#define KVM_SPSR_IRQ 3
#define KVM_SPSR_FIQ 4
#define KVM_NR_SPSR 5

struct kvm_regs{
	struct user_pt_regs regs;
	__u64 sp_el1;
	__u64 elr_el1;
	__u64 spsr[KVM_NR_SPSR];
	struct user_fpsimd_state fp_regs;
};

struct kvm_vcpu_init{
	__u32 target;
	__u32 features[7];
};

struct kvm_sync_regs{
	__u64 device_irq_level;
};

#define KVM_ARM_DEV_EL1_VTIMER (1U<<0)
#define KVM_ARM_DEV_EL1_PTIMER (1U<<1)
#define KVM_ARM_DEV_PMU (1U<<2)
#define KVM_ARM_IRQ_VCPU2_SHIFT 28
#define KVM_ARM_IRQ_VCPU2_MASK 0xf
#define KVM_ARM_IRQ_TYPE_SHIFT 24
#define KVM_ARM_IRQ_TYPE_MASK 0xf
#define KVM_ARM_IRQ_VCPU_SHIFT 16
#define KVM_ARM_IRQ_VCPU_MASK 0xff
#define KVM_ARM_IRQ_NUM_SHIFT 0
#define KVM_ARM_IRQ_NUM_MASK 0xffff
#define KVM_ARM_IRQ_TYPE_CPU 0
#define KVM_ARM_IRQ_TYPE_SPI 1
#define KVM_ARM_IRQ_TYPE_PPI 2
#define KVM_ARM_IRQ_CPU_IRQ 0
#define KVM_ARM_IRQ_CPU_FIQ 1

#define KVM_ARM_TARGET_GENERIC_V8 5
#define KVM_ARM_VCPU_POWER_OFF 0
#define KVM_ARM_VCPU_EL1_32BIT 1
#define KVM_ARM_VCPU_PSCI_0_2 2
#define KVM_ARM_VCPU_PMU_V3 3
#define KVM_ARM_VCPU_SVE 4
#define KVM_ARM_VCPU_PTRAUTH_ADDRESS 5
#define KVM_ARM_VCPU_PTRAUTH_GENERIC 6
#define KVM_ARM_VCPU_HAS_EL2 7

#define KVM_PSCI_FN_BASE 0x95c1ba5e
#define KVM_PSCI_FN(n) (KVM_PSCI_FN_BASE+(n))
#define KVM_PSCI_FN_CPU_SUSPEND KVM_PSCI_FN(0)
#define KVM_PSCI_FN_CPU_OFF KVM_PSCI_FN(1)
#define KVM_PSCI_FN_CPU_ON KVM_PSCI_FN(2)
#define KVM_PSCI_FN_MIGRATE KVM_PSCI_FN(3)

#define KVM_REG_ARM_COPROC_MASK 0x000000000fff0000ULL
#define KVM_REG_ARM_COPROC_SHIFT 16
#define KVM_REG_ARM_CORE (0x0010U<<KVM_REG_ARM_COPROC_SHIFT)
#define KVM_REG_ARM_CORE_REG(name) (offsetof(struct kvm_regs,name)/sizeof(__u32))
#define KVM_REG_ARM64_SYSREG (0x0013U<<KVM_REG_ARM_COPROC_SHIFT)
#define __ARM64_SYS_REG(op0,op1,crn,crm,op2) \
	(KVM_REG_ARM64|KVM_REG_ARM64_SYSREG|(((op0)&3ULL)<<14)|(((op1)&7ULL)<<11)| \
	(((crn)&15ULL)<<7)|(((crm)&15ULL)<<3)|((op2)&7ULL))
#define ARM64_SYS_REG(...) (__ARM64_SYS_REG(__VA_ARGS__)|KVM_REG_SIZE_U64)
#define KVM_REG_ARM_PTIMER_CTL ARM64_SYS_REG(3,3,14,2,1)
#define KVM_REG_ARM_PTIMER_CVAL ARM64_SYS_REG(3,3,14,2,2)
#define KVM_REG_ARM_PTIMER_CNT ARM64_SYS_REG(3,3,14,0,1)
#define KVM_REG_ARM_TIMER_CTL ARM64_SYS_REG(3,3,14,3,1)
/* These Linux IDs intentionally retain the historical CVAL/CNT swap. */
#define KVM_REG_ARM_TIMER_CVAL ARM64_SYS_REG(3,3,14,0,2)
#define KVM_REG_ARM_TIMER_CNT ARM64_SYS_REG(3,3,14,3,2)

#endif
