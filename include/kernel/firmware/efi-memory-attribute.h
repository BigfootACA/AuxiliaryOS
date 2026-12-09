/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_EFI_MEMORY_ATTRIBUTE_H
#define KERNEL_FIRMWARE_EFI_MEMORY_ATTRIBUTE_H

#include<kernel/firmware/efi-domain.h>

typedef enum efi_memory_attribute_change{
	EFI_MEMORY_ATTRIBUTE_SET,
	EFI_MEMORY_ATTRIBUTE_CLEAR,
	EFI_MEMORY_ATTRIBUTE_REPLACE,
}efi_memory_attribute_change;

/* EFI_SUCCESS when the Runtime owns or maps all of [address,address+size),
 * whatever protection its pages have. */
extern efi_status efi_domain_check_owned(efi_domain*domain,uint64_t address,uint64_t size);
extern efi_status efi_domain_get_memory_attributes(efi_domain*domain,uint64_t address,uint64_t size,uint64_t*attributes);
extern efi_status efi_domain_update_memory_attributes(
	efi_domain*domain,uint64_t address,uint64_t size,uint64_t attributes,efi_memory_attribute_change change
);
/*
 * Sets the memory type of pages the Runtime allocated (pages, pool or image)
 * to exactly one of EFI_MEMORY_UC, WC, WT or WB, as firmware maps them:
 * Device-nGnRnE, Normal non-cacheable, write-through or write-back. The range
 * is cleaned and invalidated from the data cache. Freeing or reallocating a
 * page returns it to write-back.
 */
extern efi_status efi_domain_set_memory_cache(efi_domain*domain,uint64_t address,uint64_t size,uint64_t cache);
/* Returns every page to write-back, as ExitBootServices hands the identity
 * translation over: no page is left mapped by a firmware-time memory type. */
extern void efi_domain_reset_memory_cache(efi_domain*domain);

#endif
