/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_UEFI_ARM64_EL1_PRIVATE_H
#define KERNEL_UEFI_ARM64_EL1_PRIVATE_H

#include"../virtual.h"
#include"../execution-private.h"
#include"cpu-state-private.h"
#include<kernel/virt/identity-memory.h>
#include<arch/arm64/native-virt.h>
#include<kernel/mm/notifier.h>

typedef struct efi_el1_domain{
	efi_domain_attachment attachment;
	virt_vm*vm;
	virt_identity_memory*memory;
	mm_notifier firmware_mappings;
	spinlock ids_lock;
	uint64_t ids[ARM64_NATIVE_MAX_VCPUS/64];
}efi_el1_domain;

typedef struct efi_el1_thread{
	efi_el1_domain*domain;
	virt_vcpu*vcpu;
	arm64_native_state state;
	arm64_native_nv_context nv_context;
	arm64_native_nv_lower lower;
	unsigned id;
	bool initialized;
	bool exception_pending;
	bool unchanged_writes;
	bool restore_vbar;
	bool context_assistance;
	bool lower_assistance;
	bool lower_unchanged_writes;
	efi_arm64_cpu_state*translation_lease;
	efi_arm64_cpu_state*lower_translation_lease;
}efi_el1_thread;

extern int efi_el1_export(efi_execution*image,task*owner,cpu_context_aarch64*context,bool accelerate);
extern void efi_el1_import(efi_execution*image,task*owner,cpu_context_aarch64*context,const virt_exit*exit);
extern void efi_el1_release_lease(efi_el1_thread*thread);
extern int efi_el1_export_translation(efi_execution*image,bool accelerate);

#endif
