/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_BLOCK_CONTEXT_H
#define EFI_FIXTURE_BLOCK_CONTEXT_H

#include"block-contract.h"
#include<efi/efi_spec.h>
#include<efi/protocols/block_io.h>
#include<efi/protocols/disk_io.h>
#include<efi/protocols/partition_info.h>
#include<limits.h>

#define EFI_BLOCK_BUFFER_PAGES 4
#define EFI_BLOCK_BUFFER_BYTES (EFI_BLOCK_BUFFER_PAGES*4096)

typedef enum block_buffer_slot{
	BLOCK_BUFFER_WORK,
	BLOCK_BUFFER_CHECK,
	BLOCK_BUFFER_PATCH,
	BLOCK_BUFFER_COUNT,
}block_buffer_slot;

typedef struct block_fixture_device{
	efi_handle handle;
	block_fixture_marker marker;
	efi_block_io_protocol*block;
	efi_block_io2_protocol*block2;
	efi_disk_io_protocol*disk;
	efi_disk_io2_protocol*disk2;
	efi_address backup;
	bool saved;
}block_fixture_device;

typedef struct block_fixture_context{
	efi_system_table*system;
	efi_boot_services*boot;
	block_fixture_device devices[BLOCK_FIXTURE_COUNT];
	efi_address buffers[BLOCK_BUFFER_COUNT];
	efi_event event;
	block_fixture_slot current_slot;
	const char16*phase;
	const char16*failure;
	efi_status actual;
	efi_status expected;
}block_fixture_context;

extern block_fixture_context block_fixture;
extern bool block_status(efi_status actual,efi_status expected);
extern bool block_valid(bool condition,const char16*message);
extern bool block_bytes_equal(const void*left,const void*right,size_t bytes);
extern bool block_partition_check(block_fixture_device*device,const void*expected,size_t bytes);
extern bool block_transfer_tests(block_fixture_device*device);
extern bool block_token_tests(block_fixture_device*device);

#endif
