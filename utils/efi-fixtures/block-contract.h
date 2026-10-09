/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_BLOCK_CONTRACT_H
#define EFI_FIXTURE_BLOCK_CONTRACT_H

#include<efi/efi_types.h>

#define EFI_BLOCK_FIXTURE_SIGNATURE SIGNATURE_64('B','L','K','T','E','S','T','S')
#define EFI_BLOCK_FIXTURE_PROTOCOL_GUID {0xF419053A,0x12BA,0x432B,{0xA8,0x12,0xC9,0x14,0x20,0x07,0x39,0x81}}
#define EFI_BLOCK_FIXTURE_SCRATCH_BLOCKS 4

typedef enum block_fixture_slot{
	BLOCK_PARENT_512,
	BLOCK_PARTITION_512,
	BLOCK_PARENT_4096,
	BLOCK_PARTITION_4096,
	BLOCK_READONLY,
	BLOCK_MOUNTED,
	BLOCK_FIXTURE_COUNT,
}block_fixture_slot;

typedef struct block_fixture_marker{
	uint64_t signature;
	block_fixture_slot slot;
	uint32_t block_size;
	uint64_t block_count;
	efi_lba scratch_lba;
	uintn_t scratch_blocks;
	efi_handle parent;
	efi_lba partition_start_lba;
	uint32_t partition_number;
}block_fixture_marker;

#endif
