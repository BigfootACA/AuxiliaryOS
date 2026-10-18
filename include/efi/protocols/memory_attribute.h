/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_MEMORY_ATTRIBUTE_H
#define EFI_PROTOCOL_MEMORY_ATTRIBUTE_H

#include<efi/efi_types.h>
#include<efi/efi_status.h>

#define EFI_MEMORY_ATTRIBUTE_PROTOCOL_GUID {0xf4560cf6,0x40ec,0x4b4a,{0xa1,0x92,0xbf,0x1d,0x57,0xd0,0xb1,0x89}}

typedef struct efi_memory_attribute_protocol efi_memory_attribute_protocol;
typedef efi_status(efiapi*efi_get_memory_attributes)(efi_memory_attribute_protocol*protocol,uint64_t address,uint64_t size,uint64_t*attributes);
typedef efi_status(efiapi*efi_set_memory_attributes)(efi_memory_attribute_protocol*protocol,uint64_t address,uint64_t size,uint64_t attributes);
typedef efi_status(efiapi*efi_clear_memory_attributes)(efi_memory_attribute_protocol*protocol,uint64_t address,uint64_t size,uint64_t attributes);

struct efi_memory_attribute_protocol{
	efi_get_memory_attributes get_memory_attributes;
	efi_set_memory_attributes set_memory_attributes;
	efi_clear_memory_attributes clear_memory_attributes;
};

extern const efi_guid gEfiMemoryAttributeProtocolGuid;

#endif
