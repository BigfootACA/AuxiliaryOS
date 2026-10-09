/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_FILE_CONTEXT_H
#define EFI_FIXTURE_FILE_CONTEXT_H

#include"file-contract.h"
#include<efi/efi_spec.h>
#include<efi/guids/file_info.h>
#include<efi/protocols/simple_filesystem.h>
#include<efi/protocols/loaded_image.h>
#include<limits.h>

typedef enum file_volume_slot{
	FILE_VOLUME_ROOT,
	FILE_VOLUME_WRITABLE,
	FILE_VOLUME_READONLY,
	FILE_VOLUME_COUNT,
}file_volume_slot;

typedef enum file_handle_slot{
	FILE_DIRECTORY,
	FILE_MAIN,
	FILE_SECOND,
	FILE_UNICODE,
	FILE_ASYNC,
	FILE_HANDLE_COUNT,
}file_handle_slot;

typedef union file_info_buffer{
	uint64_t align;
	uint8_t bytes[1024];
}file_info_buffer;

typedef struct file_fixture_context{
	efi_system_table*system;
	efi_boot_services*boot;
	efi_handle image;
	efi_handle volume_handles[FILE_VOLUME_COUNT];
	efi_file_protocol*volumes[FILE_VOLUME_COUNT];
	efi_file_protocol*files[FILE_HANDLE_COUNT];
	efi_event token_event;
	const char16*phase;
	const char16*failure;
	efi_status actual;
	efi_status expected;
}file_fixture_context;

extern file_fixture_context file_fixture;
extern const efi_guid file_info_guid;
extern const efi_guid file_system_info_guid;
extern const efi_guid file_label_guid;
extern bool file_status(efi_status actual,efi_status expected);
extern bool file_valid(bool condition,const char16*message);
extern bool file_name_equal(const char16*left,const char16*right);
extern bool file_query(efi_file_protocol*file,const efi_guid*guid,file_info_buffer*buffer,uintn_t*size);
extern bool file_operation_tests(void);
extern bool file_operation_finish(void);
extern bool file_async_tests(void);
extern void file_operation_cleanup(void);

#endif
