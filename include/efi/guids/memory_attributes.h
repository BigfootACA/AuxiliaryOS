// SPDX-License-Identifier: LGPL-3.0-or-later

#ifndef EFI_MEMORY_ATTRIBUTES_H
#define EFI_MEMORY_ATTRIBUTES_H
#include<efi/efi_types.h>
#define EFI_MEMORY_ATTRIBUTES_TABLE_GUID {0xDCFA911D,0x26EB,0x469F,{0xA2,0x20,0x38,0xB7,0xDC,0x46,0x12,0x20}}
#define EFI_MEMORY_ATTRIBUTES_TABLE_VERSION 2U
#define EFI_MEMORY_ATTRIBUTES_FLAGS_RT_FORWARD_CONTROL_FLOW_GUARD 1U
typedef struct efi_memory_attributes_table{
	uint32_t version;
	uint32_t entry_count;
	uint32_t descriptor_size;
	uint32_t flags;
}efi_memory_attributes_table;
#endif
