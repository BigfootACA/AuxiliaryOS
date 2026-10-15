/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef USER_KVM_TEST_H
#define USER_KVM_TEST_H

#include<linux/kvm.h>
#include<stdint.h>
#include<stdbool.h>

#define TEST_PAGE 4096
#define TEST_RAM UINT64_C(0x10000000)
#define TEST_MMIO UINT64_C(0x28000000)
#define REG64(_field) (KVM_REG_ARM64|KVM_REG_SIZE_U64|KVM_REG_ARM_CORE|KVM_REG_ARM_CORE_REG(_field))
#define REG128(_field) (KVM_REG_ARM64|KVM_REG_SIZE_U128|KVM_REG_ARM_CORE|KVM_REG_ARM_CORE_REG(_field))

extern bool check(bool success,const char*description);
extern int set_reg(int cpu,uint64_t id,uint64_t value);
extern uint64_t get_reg(int cpu,uint64_t id);
extern bool mmio(int cpu,struct kvm_run*run,uint64_t address,unsigned size,bool write);
extern void finish_pending(int cpu,struct kvm_run*run);
extern void kvm_power_tests(int device,uint8_t*ram);
extern void kvm_interrupt_tests(int device,uint8_t*ram);
extern void kvm_vgic_tests(int device);
extern void kvm_cpu_tests(int device);
extern char kvm_guest_start[],kvm_guest_hvc[],kvm_guest_smc[],kvm_guest_bad_hvc[];
extern char kvm_guest_secondary[],kvm_guest_wfi[],kvm_guest_wfe[];
extern char kvm_guest_irq_wait[],kvm_guest_irq_after[],kvm_guest_irq_active[],kvm_guest_irq_loop[],kvm_guest_irq_masked[];
extern char kvm_guest_vtimer[],kvm_guest_ptimer[],kvm_guest_counters[],kvm_guest_ptval[],kvm_guest_vtval[],kvm_guest_vectors[];
extern char kvm_guest_be_mmio[];

#endif
