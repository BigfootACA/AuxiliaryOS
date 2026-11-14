/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_DOMAIN_MEMORY_VIEWS_H
#define KERNEL_UEFI_DOMAIN_MEMORY_VIEWS_H

#include"memory-arena.h"
#include<kernel/mm/pinned-views.h>

#define EFI_PRIVATE_RAM_ACCESS (VM_READ|VM_WRITE|VM_EXEC)

/* Firmware mappings describe S1 permissions. The physical view describes
 * private backing and its maximum permissions, independently of caller S1. */
extern int efi_domain_map_views(efi_domain*domain,mm_pinned_region*memory,uint32_t prot,uint32_t maximum);
extern int efi_domain_unmap_views(efi_domain*domain,mm_pinned_region*memory);
extern int efi_domain_protect_views(efi_domain*domain,uintn_t address,size_t pages,efi_allocation_source source,uint32_t prot);
extern int efi_domain_protect_owned_views(const efi_arena_view*arena,size_t first,size_t pages,uint32_t prot);

#endif
