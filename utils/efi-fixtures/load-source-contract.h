/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_LOAD_SOURCE_CONTRACT_H
#define EFI_FIXTURE_LOAD_SOURCE_CONTRACT_H

#include<efi/efi_spec.h>
#include<efi/protocols/load_file.h>
#include<efi/protocols/simple_filesystem.h>
#include<efi/protocols/loaded_image.h>
#include<efi/guids/file_info.h>

#define EFI_SOURCE_FIXTURE_GUID {0x280780a3,0xba2a,0x4c6c,{0x9e,0x52,0x0a,0xab,0xa4,0xf2,0x8c,0x23}}
#define EFI_SOURCE_CONTRACT_SIGNATURE UINT64_C(0x4c4f414453524345)
#define EFI_SOURCE_LARGE_BYTES 36325888U

typedef enum efi_source_fixture_mode{
	EFI_SOURCE_VALID,
	EFI_SOURCE_UNSUPPORTED,
	EFI_SOURCE_TOO_LARGE,
	EFI_SOURCE_GROW,
	EFI_SOURCE_GROW_VALID,
	EFI_SOURCE_BAD_COUNT,
	EFI_SOURCE_SHORT_READ,
	EFI_SOURCE_BAD_HANDLE,
	EFI_SOURCE_NOT_READY,
	EFI_SOURCE_UPDATE_PATH,
	EFI_SOURCE_LARGE,
	EFI_SOURCE_FAULT,
}efi_source_fixture_mode;

typedef struct efi_source_child_contract{
	uint64_t signature;
	efi_handle parent;
	efi_handle device;
	const uint8_t*path;
	uintn_t path_size;
	uintn_t entries;
}efi_source_child_contract;

#endif
