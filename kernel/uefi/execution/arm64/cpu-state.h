/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_ARM64_CPU_STATE_H
#define KERNEL_UEFI_ARM64_CPU_STATE_H

#include<kernel/firmware/efi-domain.h>
#include<kernel/mm/arm64-stage1.h>
#include<context.h>
#include<kernel/task/context.h>
#include<kernel/task/exec.h>
#include<kernel/mm/pinned.h>
#include<kernel/core/kexec-arm64.h>
struct kexec_plan;
struct efi_execution;

extern int efi_arm64_cpu_prepare(efi_domain*domain);
extern int efi_arm64_cpu_bind(struct efi_execution*image);
extern int efi_arm64_cpu_thread_init(struct efi_execution*image);
extern arm64_stage1_level efi_arm64_cpu_current_level(const struct efi_execution*image);
extern int efi_arm64_cpu_read(efi_domain*domain,arm64_stage1_register reg,uint64_t*value);
extern int efi_arm64_cpu_read_level(efi_domain*domain,arm64_stage1_level level,arm64_stage1_register reg,uint64_t*value);
extern int efi_arm64_cpu_write(efi_domain*domain,arm64_stage1_register reg,uint64_t value);
#if defined(HAVE_cpu_context_aarch64)
/* image is the live task binding, which retains its CPU attachment and MM views. */
extern int efi_arm64_cpu_fetch_instruction(struct efi_execution*image,uint64_t address,uint32_t*instruction);
extern int efi_arm64_cpu_write_frame(efi_domain*domain,cpu_context_aarch64*frame,arm64_stage1_register reg,uint64_t value);
extern int efi_arm64_cpu_write_level_frame(
	efi_domain*domain,arm64_stage1_level level,cpu_context_aarch64*frame,
	arm64_stage1_register reg,uint64_t value
);
extern bool efi_arm64_cpu_atomic_fault(struct efi_execution*image,cpu_context_aarch64*frame);
#endif
extern int efi_arm64_cpu_resume(efi_domain*domain);
extern int efi_arm64_cpu_resume_image(struct efi_execution*image);
extern int efi_arm64_cpu_probe_level(struct efi_execution*image,arm64_stage1_level level,uint64_t address,size_t size,uint32_t permissions);
extern int efi_arm64_cpu_cache_pin(efi_domain*domain,uint64_t address,uint32_t permissions,mm_pinned_region**pin,uintn_t*physical);
extern int efi_arm64_cpu_cache_pin_level(
	efi_domain*domain,arm64_stage1_level level,uint64_t address,
	uint32_t permissions,mm_pinned_region**pin,uintn_t*physical
);
extern bool efi_arm64_cpu_memory_fault(struct efi_execution*image,cpu_context*context);
/* Patches a successfully emulated trapped instruction at pc. */
extern void efi_arm64_patch_note(struct efi_execution*image,uint64_t pc,uint32_t instruction);
/* Emulates a patched site named by an SVC immediate. */
extern exec_fast_result efi_arm64_patch_trap(struct efi_execution*image,cpu_context*context);
/* Replaces a patched word fetched at pc with the instruction it stands for. */
extern void efi_arm64_patch_unpatch(struct efi_execution*image,uint64_t pc,uint32_t*word);
/* Reverts the patches of a code page the guest writes to. */
extern bool efi_arm64_patch_write_fault(struct efi_execution*image,cpu_context*context);
/* Emulates an access to the host serial port the loader drives directly. */
extern bool efi_arm64_serial_fault(struct efi_execution*image,cpu_context*context);
extern int efi_arm64_cpu_memory_access(struct efi_execution*image,struct mm_struct*mm,const exec_memory_access*access);
extern int efi_arm64_cpu_translate(
	efi_domain*domain,uint64_t address,arm64_stage1_access access,
	arm64_stage1_level level,uint64_t*par
);
extern int efi_arm64_cpu_invalidate(efi_domain*domain);
extern int efi_arm64_cpu_invalidate_level(efi_domain*domain,arm64_stage1_level level);
extern int efi_arm64_cpu_translate_level(
	efi_domain*domain,arm64_stage1_level bank,uint64_t address,
	arm64_stage1_access access,arm64_stage1_level level,bool mmu_disabled,uint64_t*par
);
extern int efi_arm64_cpu_hold(efi_domain*domain,struct kexec_plan*plan);
extern void efi_arm64_cpu_unseal(efi_domain*domain);
extern int efi_arm64_cpu_handoff(efi_domain*domain,kexec_target*target,kexec_arm64_mmu*mmu,struct mm_pinned_region*bridge);
extern int efi_arm64_cpu_handoff_level(
	efi_domain*domain,arm64_stage1_level level,kexec_target*target,
	kexec_arm64_mmu*mmu,struct mm_pinned_region*bridge
);
extern int efi_arm64_cpu_snapshot(efi_domain*domain,arm64_stage1_level level,kexec_arm64_mmu*mmu);
extern int efi_arm64_cpu_capture(
	struct efi_execution*image,kexec_target*target,
	kexec_arm64_mmu*mmu,struct mm_pinned_region*bridge
);
static inline uint64_t efi_arm64_cpu_handoff_vbar(uint64_t loader,uint64_t retained){
	return loader?:retained;
}
extern int efi_arm64_cpu_apply_handoff(struct efi_execution*image,kexec_arm64_handoff*handoff,const kexec_arm64_mmu*active);
/* EBS finalization keeps derived mappings allocated, preserving the accepted
 * physical Memory Map. They are discarded with the former kernel at commit. */
extern int efi_arm64_cpu_finalize(efi_domain*domain);

#endif
