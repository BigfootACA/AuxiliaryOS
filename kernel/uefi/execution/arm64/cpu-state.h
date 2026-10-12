/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_ARM64_CPU_STATE_H
#define KERNEL_UEFI_ARM64_CPU_STATE_H

#include<kernel/firmware/efi-domain.h>
#include<kernel/mm/arm64-stage1.h>
struct kexec_plan;

extern int efi_arm64_cpu_prepare(efi_domain*domain);
extern int efi_arm64_cpu_read(efi_domain*domain,arm64_stage1_register reg,uint64_t*value);
extern int efi_arm64_cpu_write(efi_domain*domain,arm64_stage1_register reg,uint64_t value);
extern int efi_arm64_cpu_translate(
	efi_domain*domain,uint64_t address,arm64_stage1_access access,
	arm64_stage1_level level,uint64_t*par
);
extern int efi_arm64_cpu_invalidate(efi_domain*domain);
extern int efi_arm64_cpu_hold(efi_domain*domain,struct kexec_plan*plan);
extern void efi_arm64_cpu_unseal(efi_domain*domain);

#endif
