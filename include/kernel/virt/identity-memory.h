/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_VIRT_IDENTITY_MEMORY_H
#define KERNEL_VIRT_IDENTITY_MEMORY_H

#include<kernel/virt/vm.h>

struct mm_struct;
typedef struct virt_identity_memory virt_identity_memory;

/* Grant only explicitly pinned RAM whose source VA equals its physical
 * address. Source VMA permissions remain Stage-2 restrictions with S1 off.
 * The owner retains the VM and observes source-MM invalidation. */
extern virt_identity_memory*virt_identity_memory_create(struct mm_struct*mm,virt_vm*vm);
extern void virt_identity_memory_destroy(virt_identity_memory*source);
/* Capture all authorized ranges and publish one complete immutable root.
 * EAGAIN requests a fresh snapshot; every failure preserves the old view. */
extern int virt_identity_memory_refresh(virt_identity_memory*source);

#endif
