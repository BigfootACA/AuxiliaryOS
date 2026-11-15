/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef VIRT_ARM64_NATIVE_OBJECTS_H
#define VIRT_ARM64_NATIVE_OBJECTS_H

#include<arch/arm64/native-virt.h>
#include<arch/arm64/hyp-space.h>
#include<arch/arm64/virt-stage2.h>
#include<kernel/core/spinlock.h>

struct arm64_native_vm{
	unsigned refs;
	unsigned vmid;
	unsigned active;
	uint64_t invalidate_epoch;
	bool revoked;
	bool native_pou;
	spinlock lock;
	uint64_t cpus[ARM64_NATIVE_MAX_VCPUS/64];
	arm64_native_vcpu*vcpus[ARM64_NATIVE_MAX_VCPUS];
	virt_memory_view*memory;
	arm64_stage2*stage2;
};

struct arm64_native_vcpu{
	unsigned refs;
	unsigned id;
	unsigned busy;
	unsigned interrupt_lines;
	unsigned timer_levels;
	bool stopped;
	bool cache_ready;
	bool setway_flushed;
#ifdef CONFIG_SELFTEST
	unsigned int test_setway_flushes;
#endif
	/* VM.lock guards eligibility for grants checked before memory publication. */
	bool memory_entry_ready;
	bool frontend_mmio;
	uint64_t frontend_esr;
	arm64_native_vm*vm;
	mm_pinned_region*context;
	arm64_hyp_space*space;
};

extern int arm64_native_flush_vmid(unsigned id);

static inline bool arm64_native_claim_cpu(arm64_native_vcpu*vcpu){
	unsigned expected=0;
	return __atomic_compare_exchange_n(&vcpu->busy,&expected,1,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED);
}

#endif
