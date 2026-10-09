/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_FILE_CONTRACT_H
#define EFI_FIXTURE_FILE_CONTRACT_H

#include<efi/efi_types.h>

#define EFI_FILE_FIXTURE_SIGNATURE SIGNATURE_64('F','I','L','E','T','E','S','T')
#define EFI_FILE_WRITABLE_MARKER L"\\efi-file-writable.marker"
#define EFI_FILE_READONLY_MARKER L"\\efi-file-readonly.marker"
#define EFI_FILE_FIXTURE_DIRECTORY L"\\efi-file-fixture"

typedef struct file_fixture_contract{
	uint64_t signature;
	uintn_t foreign_file;
}file_fixture_contract;

#endif
