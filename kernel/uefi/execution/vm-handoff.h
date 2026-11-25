/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef EFI_VM_HANDOFF_H
#define EFI_VM_HANDOFF_H

#include"execution-private.h"
#include<arch/arm64/guest-machine.h>

extern const arm64_guest_layout efi_vm_layout;
extern int efi_vm_fdt_locked(efi_domain*domain,uintn_t*address,size_t*pages);
extern acpi_snapshot*efi_vm_acpi_snapshot(uint64_t generation);
extern efi_status efi_vm_exit_prepare(efi_execution*image,const cpu_context_aarch64*context);
extern bool efi_vm_exit_continue(efi_execution*image,efi_status*status);
extern void efi_vm_run(efi_execution*image,task*owner,cpu_context*context);

#endif
