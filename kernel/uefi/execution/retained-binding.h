/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_EXECUTION_RETAINED_BINDING_H
#define KERNEL_UEFI_EXECUTION_RETAINED_BINDING_H

#include<kernel/firmware/efi-domain.h>
#include<kernel/core/kexec.h>

typedef struct efi_retained_binding efi_retained_binding;

/* Prepare retained services before EBS. Live service entries keep using SVC
 * until the irreversible handoff activation. */
extern efi_status efi_execution_retained_prepare(efi_domain*domain);
/* EBS callers retry the map after this returns EFI_INVALID_PARAMETER. */
extern efi_status efi_execution_retained_prepare_for_exit(efi_domain*domain);
/* A successful hold pins the domain. Destroy a partially populated plan on
 * failure; release the borrowed binding when a handoff is canceled. */
extern efi_status efi_execution_retained_hold(efi_domain*domain,kexec_plan*plan,efi_retained_binding**binding);
extern efi_status efi_execution_retained_hold_vm(efi_domain*domain,efi_retained_binding**binding);
/* Arm consumes only preallocated resources. Capture after competing writers
 * have stopped; the EBS owner must compare this key with the caller's MapKey. */
extern efi_status efi_execution_retained_arm(efi_retained_binding*binding,kexec_execution_level level,uintn_t*key);
/* Physical EL1 vectors used only for the post-EBS continuation window. */
extern uintn_t efi_execution_retained_vectors(const efi_retained_binding*binding);
extern void efi_execution_retained_cancel(efi_retained_binding*binding);
extern void efi_execution_retained_release(efi_retained_binding*binding);
/* Allocation-free and lock-free. Only the committing machine handoff owner
 * may activate, after all competing EFI writers have stopped. */
extern bool efi_execution_retained_activate(efi_retained_binding*binding);

#endif
