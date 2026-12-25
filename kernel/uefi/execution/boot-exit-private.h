/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_BOOT_EXIT_PRIVATE_H
#define KERNEL_UEFI_BOOT_EXIT_PRIVATE_H

#include"execution-private.h"
#include"retained-binding.h"
#include"../domain/memory-region.h"
#include<kernel/core/kexec-arm64.h>
#include<kernel/core/device-handoff.h>
#include<kernel/core/irq-retirement.h>
#include<kernel/task/handoff.h>
#include<kernel/soc/cpu-power.h>
#include<kernel/storage/block-registry.h>
#include"../providers/provider-handoff.h"

extern int efi_boot_exit_continuation(const efi_execution*image,const cpu_context_aarch64*cpu,kexec_target*target);
extern bool efi_boot_exit_runtime_level_supported(kexec_execution_level level);
extern void efi_boot_exit_signal_notifications(efi_domain*domain);
extern void efi_boot_exit_signal_exit_notifications(efi_domain*domain);

typedef struct efi_boot_exit{
	kexec_plan*plan;
	kexec_arm64_handoff*architecture;
	sched_handoff*scheduler;
	cpu_shutdown_plan*cpus;
	device_handoff_plan*devices;
	efi_provider_handoff*providers;
	irq_retirement_state interrupts;
	efi_retained_binding*runtime;
	efi_execution*image;
	kexec_target target;
	kexec_arm64_mmu mmu;
	efi_memory_region*bridge;
	efi_memory_region*psci;
	/* The disks the running images were loaded from, pinned for the handoff. */
	gendisk*boot_disks[EFI_IMAGE_CALL_DEPTH+2U];
	uintn_t key;
	uint64_t arena_generation;
	uint64_t memory_generation;
	/* When the loader's ExitBootServices began this handoff, in milliseconds. */
	uint64_t started;
	bool devices_offline;
	bool tasks_frozen;
	bool architecture_held;
	bool vm;
}efi_boot_exit;

extern bool efi_boot_exit_verify_retained(efi_boot_exit*exit,const char**reason);

extern const kexec_backend_ops efi_boot_exit_backend;
extern void efi_boot_exit_release(efi_execution*image);
extern void efi_boot_exit_check_layout(efi_execution*image);
extern bool efi_service_boot_exit(efi_execution*image,task*owner,cpu_context*context);
#if defined(__aarch64__)
/* Once per image: if caller is in a Windows loader, patch the kernel errata
 * this platform needs into it. See arm64/nt-errata.c. */
extern unsigned efi_nt_errata_patch(efi_execution*image,uint64_t caller);
#endif
extern bool efi_service_boot_exit_continue(efi_execution*image,efi_status*status);

#endif
