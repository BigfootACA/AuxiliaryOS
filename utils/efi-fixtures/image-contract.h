/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_IMAGE_CONTRACT_H
#define EFI_FIXTURE_IMAGE_CONTRACT_H

#include<efi/efi_spec.h>
#include<efi/protocols/loaded_image.h>

#define EFI_IMAGE_CONTRACT_SIGNATURE SIGNATURE_64('I','M','G','P','R','O','B','E')
#define EFI_IMAGE_MARKER_PROTOCOL_GUID {0x09FEC19A,0x1E27,0x4912,{0xA5,0x09,0xD3,0x31,0x91,0x62,0x87,0xF4}}
#define EFI_IMAGE_EXIT_TEXT L"child exit"

typedef enum image_fixture_kind{
	IMAGE_FIXTURE_APPLICATION,
	IMAGE_FIXTURE_BOOT_DRIVER,
	IMAGE_FIXTURE_RUNTIME_DRIVER,
}image_fixture_kind;

typedef enum image_child_mode{
	IMAGE_CHILD_RETURN,
	IMAGE_CHILD_EXIT_DATA,
	IMAGE_CHILD_EXIT_NULL,
	IMAGE_CHILD_EXIT_SUCCESS_DATA,
	IMAGE_CHILD_EXIT_VALIDATION,
	IMAGE_CHILD_NESTED,
	IMAGE_CHILD_RESIDENT,
}image_child_mode;

typedef enum image_parent_mode{
	IMAGE_PARENT_FULL,
	IMAGE_PARENT_PUBLISH,
	IMAGE_PARENT_CONSUME,
}image_parent_mode;

typedef enum image_child_failure{
	IMAGE_CHILD_OK,
	IMAGE_CHILD_BAD_CONTRACT,
	IMAGE_CHILD_BAD_PARENT,
	IMAGE_CHILD_BAD_SYSTEM,
	IMAGE_CHILD_BAD_TYPES,
	IMAGE_CHILD_BAD_ENTRY,
	IMAGE_CHILD_BAD_PATH,
	IMAGE_CHILD_BAD_EXIT,
	IMAGE_CHILD_BAD_NESTED,
	IMAGE_CHILD_BAD_EVENT,
}image_child_failure;

typedef struct image_exit_payload{
	char16 text[sizeof(EFI_IMAGE_EXIT_TEXT)/sizeof(char16)];
	uint8_t binary[6];
}image_exit_payload;

typedef struct image_contract{
	uint64_t signature;
	image_child_mode mode;
	image_fixture_kind kind;
	efi_handle parent;
	efi_system_table*system;
	const efi_device_path_protocol*path;
	uintn_t path_size;
	const void*nested_source;
	uintn_t nested_size;
	efi_status desired_status;
	efi_status unload_status;
	volatile unsigned entries;
	volatile unsigned unloads;
	volatile unsigned touches;
	volatile unsigned nested_entries;
	volatile unsigned notifications;
	volatile efi_status active_unload_status;
	volatile image_child_failure failure;
	efi_handle child;
	efi_event event;
	void*exit_source;
	void*code_address;
	void*data_address;
}image_contract;

typedef efiapi efi_status(*image_marker_touch)(image_contract*contract,uint64_t cookie);

typedef struct image_marker_protocol{
	uint64_t signature;
	image_marker_touch touch;
	image_contract*contract;
	efi_handle image;
	efi_event event;
}image_marker_protocol;

#endif
