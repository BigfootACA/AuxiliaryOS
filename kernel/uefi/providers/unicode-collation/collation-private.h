/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROVIDER_UNICODE_COLLATION_PRIVATE_H
#define KERNEL_UEFI_PROVIDER_UNICODE_COLLATION_PRIVATE_H

#include"../provider-private.h"
#include<efi/protocols/unicode_collation.h>

#define EFI_UNICODE_COLLATION_STRING_LIMIT 4096U

typedef enum efi_unicode_collation_method{
	EFI_UNICODE_COLLATION_STRICOLL,
	EFI_UNICODE_COLLATION_META_IMATCH,
	EFI_UNICODE_COLLATION_STR_LOWER,
	EFI_UNICODE_COLLATION_STR_UPPER,
	EFI_UNICODE_COLLATION_FAT_TO_STR,
	EFI_UNICODE_COLLATION_STR_TO_FAT,
	EFI_UNICODE_COLLATION_METHOD_COUNT,
}efi_unicode_collation_method;

typedef struct efi_unicode_collation_state{
	uintn_t stubs;
	uintn_t backing;
	uintn_t collation2;
	uintn_t handle;
	bool published;
}efi_unicode_collation_state;

#endif
