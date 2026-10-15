/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef VIRT_KVM_PRIVATE_H
#define VIRT_KVM_PRIVATE_H

#include<linux/kvm.h>
#include<arch/arm64/native-virt.h>
#include<arch/arm64/virt-gic.h>
#include<arch/arm64/virt-cpu.h>
#include<kernel/virt/user-memory.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/pinned.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/fd.h>
#include<kernel/task/sync.h>

typedef struct kvm_vm kvm_vm;
typedef struct kvm_cpu kvm_cpu;

typedef enum kvm_timer_kind{
	KVM_TIMER_PHYSICAL,
	KVM_TIMER_VIRTUAL,
	KVM_TIMER_COUNT,
}kvm_timer_kind;

struct kvm_vm{
	unsigned refs;
	virt_vm*core;
	virt_user_memory*source;
	virt_engine_info info;
	mutex control;
	/* Firmware power transitions never take a target's execution mutex. */
	spinlock power_lock;
	arm_vgic*vgic;
	arm64_guest_cpu*model;
	unsigned active_runs;
	bool device_updating;
	unsigned timer_irqs[KVM_TIMER_COUNT];
	uint64_t timer_offsets[KVM_TIMER_COUNT];
	uint64_t cpu_ids[ARM64_NATIVE_MAX_VCPUS/64];
	kvm_cpu*cpus[ARM64_NATIVE_MAX_VCPUS];
};

typedef struct kvm_pending_mmio{
	bool active;
	bool write;
	bool sign_extend;
	bool wide;
	bool big_endian;
	unsigned size;
	unsigned reg;
}kvm_pending_mmio;

typedef enum kvm_cpu_power{
	KVM_POWER_RUNNABLE=KVM_MP_STATE_RUNNABLE,
	KVM_POWER_STOPPED=KVM_MP_STATE_STOPPED,
	KVM_POWER_SUSPENDED=KVM_MP_STATE_SUSPENDED,
}kvm_cpu_power;

struct kvm_cpu{
	kvm_vm*owner;
	unsigned id;
	uint64_t mpidr;
	virt_vcpu*core;
	mm_pinned_region*run_page;
	mutex control;
	bool initialized;
	bool ran;
	uint32_t features;
	unsigned interrupt_lines;
	uint64_t timer_levels;
	uint64_t timer_notified;
	kvm_cpu_power power;
	wait_queue wake;
	bool waiting;
	bool reset_pending;
	bool reset_big_endian;
	uint64_t reset_entry;
	uint64_t reset_context;
	uint64_t compat_spsr[4];
	arm64_guest_debug debug;
	kvm_pending_mmio pending;
};

extern kvm_vm*kvm_vm_ref(kvm_vm*vm);
extern void kvm_vm_unref(kvm_vm*vm);
extern int kvm_create_vm(mm_struct*mm,uint64_t type,intn_t*result);
extern int kvm_create_cpu(kvm_vm*vm,unsigned id,intn_t*result);
extern void kvm_destroy_cpu(kvm_cpu*cpu);
extern int kvm_capability(const virt_engine_info*info,uint64_t capability,intn_t*result);
extern int kvm_one_reg(kvm_cpu*cpu,mm_struct*mm,uint64_t address,bool write);
extern int kvm_reg_list(kvm_cpu*cpu,mm_struct*mm,uint64_t address);
extern int kvm_cpu_init(kvm_cpu*cpu,mm_struct*mm,uint64_t address);
extern int kvm_run_cpu(kvm_cpu*cpu);
extern void kvm_initial_state(kvm_cpu*cpu,arm64_native_state*state);
extern void kvm_power_init(kvm_cpu*cpu,uint32_t features);
extern int kvm_mp_state(kvm_cpu*cpu,mm_struct*mm,uint64_t address,bool write);
extern int kvm_apply_reset(kvm_cpu*cpu);
extern int kvm_cpu_prepare(kvm_cpu*cpu,struct kvm_run*run);
extern bool kvm_cpu_runnable(kvm_cpu*cpu);
extern void kvm_cpu_wait(kvm_cpu*cpu);
extern int kvm_irq_line(kvm_vm*vm,mm_struct*mm,uint64_t address);
extern bool kvm_timer_is_reg(uint64_t id);
extern int kvm_timer_access(kvm_cpu*cpu,arm64_native_state*state,uint64_t id,uint64_t*value,bool write,bool uapi);
extern int kvm_timer_poll(kvm_cpu*cpu,uint64_t*timeout_ms);
extern int kvm_timer_publish(kvm_cpu*cpu);
extern int kvm_device_create(kvm_vm*vm,mm_struct*mm,uint64_t address,bool legacy);
extern int kvm_cpu_device_attr(kvm_cpu*cpu,mm_struct*mm,uint64_t action,uint64_t address);
extern int kvm_vgic_prepare(kvm_vm*vm);
extern int kvm_vgic_validate_memory(kvm_vm*vm);
extern bool kvm_vgic_memory_conflict(kvm_vm*vm,uint64_t start,uint64_t size);
extern int kvm_config_begin(kvm_vm*vm);
extern void kvm_config_end(kvm_vm*vm);
extern int kvm_vgic_output(void*owner,unsigned id,bool irq,bool fiq);
extern int kvm_mpidr_write(kvm_cpu*cpu,arm64_native_state*state,uint64_t value);
extern int kvm_hypercall(kvm_cpu*cpu,struct kvm_run*run,const virt_exit*exit,bool*userspace);
extern int kvm_no_map(file*fo,mm_struct*mm,uintn_t address,off_t offset,size_t length,uint32_t prot,uint32_t flags);
extern int kvm_sysreg_exit(kvm_cpu*cpu,arm64_native_state*state,uint64_t esr);
extern uint64_t kvm_model_reg_id(kvm_vm*vm,unsigned index);
extern unsigned kvm_model_reg_count(kvm_vm*vm);
extern int kvm_model_one_reg(kvm_cpu*cpu,mm_struct*mm,const struct kvm_one_reg*reg,bool write);
extern const file_operations kvm_cpu_ops;

#endif
