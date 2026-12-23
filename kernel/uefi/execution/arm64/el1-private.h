/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_UEFI_ARM64_EL1_PRIVATE_H
#define KERNEL_UEFI_ARM64_EL1_PRIVATE_H

#include"../virtual.h"
#include"../execution-private.h"
#include"cpu-state-private.h"
#include<kernel/virt/identity-memory.h>
#include<arch/arm64/native-virt.h>
#include<kernel/mm/notifier.h>
#include<arch/arm64/guest-machine.h>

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
	/* Runs on CPU0 at EL1 itself: no virtual machine, domain or vCPU. */
	bool native;
	efi_arm64_cpu_state*translation_lease;
	efi_arm64_cpu_state*lower_translation_lease;
	arm64_guest_machine*guest;
}efi_el1_thread;

extern int efi_el1_export(efi_execution*image,task*owner,cpu_context_aarch64*context,bool accelerate);
extern void efi_el1_import(efi_execution*image,task*owner,cpu_context_aarch64*context,const virt_exit*exit);
extern void efi_el1_release_lease(efi_el1_thread*thread);
extern int efi_el1_export_translation(efi_execution*image,bool accelerate);
/* The Runtime's EL1 guest machine, if it has one (for self tests). */
extern efi_el1_domain*efi_el1_domain_find(efi_domain*domain);
/* Runs the exported state on CPU0 until the firmware leaves through one of
 * its firmware context's exceptions, then stores the state it left with. */
extern int efi_native_run(efi_execution*image,task*owner,virt_exit*exit);
/* Installs the firmware context's page pair into the Runtime once. */
extern int efi_native_prepare(efi_domain*domain);
/* Physical vector base used when native EL1 has not installed a loader vector. */
extern uintn_t efi_native_default_vectors(efi_domain*domain);

typedef enum efi_native_transition_phase{
	EFI_NATIVE_TRANSITION_BEFORE_LOCK,
	EFI_NATIVE_TRANSITION_BEFORE_TRANSITION,
	EFI_NATIVE_TRANSITION_AFTER_TRANSITION_LOCKED,
	EFI_NATIVE_TRANSITION_AFTER_TRANSITION,
}efi_native_transition_phase;

#if defined(CONFIG_FULL_SELFTEST)
typedef void(*efi_native_transition_test_hook)(
	bool away,efi_native_transition_phase phase,void*context
);
extern void efi_native_set_transition_test_hook(
	efi_native_transition_test_hook hook,void*context
);
#endif

typedef struct efi_native_serial efi_native_serial;
/* NULL with errno ENOENT when there is no console to lend. */
extern efi_native_serial*efi_native_serial_create(efi_domain*domain);
extern void efi_native_serial_destroy(efi_native_serial*serial);
/* Brackets each firmware run on its CPU. */
extern void efi_native_serial_running(efi_native_serial*serial,bool running);

#endif
