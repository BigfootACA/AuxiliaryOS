/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_CORE_KEXEC_ARM64_H
#define KERNEL_CORE_KEXEC_ARM64_H

#include<kernel/core/kexec.h>

typedef struct kexec_arm64_handoff kexec_arm64_handoff;

/* Prefer EL2 only when the current environment owns a working monitor jump.
 * An external hypervisor never grants this capability merely through CPU ID. */
extern int kexec_arm64_preferred_level(kexec_execution_level*level);

typedef struct kexec_arm64_mmu{
	uint64_t sctlr;
	uint64_t ttbr0;
	uint64_t ttbr1;
	uint64_t tcr;
	uint64_t mair;
	uint64_t vbar;
	bool apply;
}kexec_arm64_mmu;

typedef struct kexec_arm64_el2_registers{
	uint64_t hcr;
	uint64_t sctlr;
	uint64_t tcr;
	uint64_t ttbr0;
	uint64_t ttbr1;
	uint64_t mair;
	uint64_t vbar;
}kexec_arm64_el2_registers;

/* Architecture component; the caller supplies task, CPU and device quiesce.
 * Prepare runs inside the plan's backend prepare callback. Release is valid
 * before commit only. No EFI/domain/driver pointers cross the MMU-off boundary. */
extern int kexec_arm64_prepare(kexec_plan*plan,kexec_arm64_handoff**out);
extern void kexec_arm64_release(kexec_arm64_handoff*handoff);
/* Borrowed retained transition island; valid until release or machine handoff.
 * An MMU-on caller must establish and validate identity mappings for this
 * island before installing its final snapshot. No allocation in set_mmu. */
extern struct mm_pinned_region*kexec_arm64_memory(kexec_arm64_handoff*handoff);
extern struct mm_pinned_region*kexec_arm64_psci_memory(kexec_arm64_handoff*handoff);
extern int kexec_arm64_set_mmu(kexec_arm64_handoff*handoff,const kexec_arm64_mmu*mmu);
/* Explicit banks for a loader already using the EL2 translation regime.
 * A failure leaves both accepted snapshots intact. No hardware writes or
 * allocations; call after prepare and before irreversible machine quiesce. */
extern int kexec_arm64_set_banks(kexec_arm64_handoff*handoff,const kexec_arm64_mmu*el1,const kexec_arm64_el2_registers*el2);
extern noreturn void kexec_arm64_enter(kexec_arm64_handoff*handoff);

#endif
