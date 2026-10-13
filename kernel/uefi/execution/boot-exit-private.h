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
#include"../providers/provider-handoff.h"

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
	uintn_t key;
	uint64_t arena_generation;
	bool notifications_sent;
	bool tasks_frozen;
	bool architecture_held;
}efi_boot_exit;

extern const kexec_backend_ops efi_boot_exit_backend;
extern void efi_boot_exit_release(efi_execution*image);
extern void efi_boot_exit_check_layout(efi_execution*image);
extern bool efi_service_boot_exit(efi_execution*image,task*owner,cpu_context*context);
extern bool efi_service_boot_exit_continue(efi_execution*image,efi_status*status);

#endif
