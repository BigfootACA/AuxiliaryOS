/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_EFI_MEMORY_ATTRIBUTE_H
#define KERNEL_FIRMWARE_EFI_MEMORY_ATTRIBUTE_H

#include<kernel/firmware/efi-domain.h>

typedef enum efi_memory_attribute_change{
	EFI_MEMORY_ATTRIBUTE_SET,
	EFI_MEMORY_ATTRIBUTE_CLEAR,
	EFI_MEMORY_ATTRIBUTE_REPLACE,
}efi_memory_attribute_change;

extern efi_status efi_domain_get_memory_attributes(efi_domain*domain,uint64_t address,uint64_t size,uint64_t*attributes);
extern efi_status efi_domain_update_memory_attributes(
	efi_domain*domain,uint64_t address,uint64_t size,uint64_t attributes,efi_memory_attribute_change change
);

#endif
