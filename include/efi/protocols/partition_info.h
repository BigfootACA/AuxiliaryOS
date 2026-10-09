/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_PARTITION_INFO_H
#define EFI_PROTOCOL_PARTITION_INFO_H

#include<efi/efi_types.h>

#define EFI_PARTITION_INFO_PROTOCOL_GUID {0x8cf2f62c,0xbc9b,0x4821,{0x80,0x8d,0xec,0x9e,0xc4,0x21,0xa1,0xa0}}
#define EFI_PARTITION_INFO_PROTOCOL_REVISION 0x00001000U

typedef enum efi_partition_type{
	EFI_PARTITION_OTHER,
	EFI_PARTITION_MBR,
	EFI_PARTITION_GPT,
}efi_partition_type;

typedef struct cdecl_attr(packed) efi_mbr_partition_record{
	uint8_t boot_indicator;
	uint8_t start_chs[3];
	uint8_t type;
	uint8_t end_chs[3];
	uint32_t start_lba;
	uint32_t size_lba;
}efi_mbr_partition_record;

typedef struct cdecl_attr(packed) efi_gpt_partition_entry{
	efi_guid type_guid;
	efi_guid unique_guid;
	uint64_t start_lba;
	uint64_t end_lba;
	uint64_t attributes;
	char16 name[36];
}efi_gpt_partition_entry;

typedef struct cdecl_attr(packed) efi_partition_info_protocol{
	uint32_t revision;
	uint32_t type;
	uint8_t system;
	uint8_t reserved[7];
	union{
		efi_mbr_partition_record mbr;
		efi_gpt_partition_entry gpt;
	}info;
}efi_partition_info_protocol;

extern const efi_guid gEfiPartitionInfoProtocolGuid;

#endif
