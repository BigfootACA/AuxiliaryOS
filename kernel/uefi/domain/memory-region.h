/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_MEMORY_REGION_H
#define KERNEL_UEFI_MEMORY_REGION_H

#include<kernel/firmware/efi-domain.h>
#include<kernel/mm/pinned.h>
#include<kernel/mm/vma.h>
#include<list.h>

typedef struct efi_memory_region{
	list node;
	mm_pinned_region*memory;
	efi_memory_type type;
	uint32_t prot;
}efi_memory_region;

/* Object-owned identity mappings outside the AllocatePool/AllocatePages arena. */
extern efi_status efi_domain_allocate_region(efi_domain*domain,efi_memory_type type,size_t size,uint32_t prot,efi_memory_region**region);
/* As above, but the backing is contiguous and ends at or below limit. */
extern efi_status efi_domain_allocate_region_below(
	efi_domain*domain,efi_memory_type type,size_t size,uint32_t prot,uint64_t limit,efi_memory_region**region
);
/* Takes an additional reference, never consumes the caller's pinned backing. */
extern efi_status efi_domain_adopt_region(efi_domain*domain,mm_pinned_region*memory,efi_memory_type type,uint32_t prot,efi_memory_region**region);
extern efi_status efi_domain_release_region(efi_domain*domain,efi_memory_region*region);
extern void efi_regions_clear(efi_domain*domain);

#endif
