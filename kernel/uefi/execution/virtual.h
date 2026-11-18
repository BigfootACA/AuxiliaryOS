/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_UEFI_EXECUTION_VIRTUAL_H
#define KERNEL_UEFI_EXECUTION_VIRTUAL_H

#include<kernel/firmware/efi-domain.h>
#include<kernel/task/context.h>
#include<kernel/virt/engine.h>
struct efi_execution;
struct task;

extern int efi_execution_select_level(
	efi_execution_level requested,efi_execution_level*selected,virt_engine_kind*engine
);
extern int efi_execution_select_handoff(
	efi_execution_level requested,efi_handoff_mode handoff,efi_execution_level*selected,virt_engine_kind*engine
);
#if defined(__aarch64__)
extern int efi_el1_bind(struct efi_execution*image);
extern void efi_el1_release(struct efi_execution*image);
extern void efi_el1_run(struct efi_execution*image,struct task*owner,cpu_context*context);
#endif

#endif
