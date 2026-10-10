/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_HII_CONTRACT_H
#define EFI_FIXTURE_HII_CONTRACT_H

#define EFI_HII_FIXTURE_LIST_LENGTH 114
#define EFI_HII_FIXTURE_MARKER 0x31494948

#ifndef _ASM_FILE
#include<efi/efi_spec.h>
#include<efi/protocols/hii_package_list.h>
#include<efi/protocols/loaded_image.h>

#define EFI_HII_FIXTURE_LIST_GUID {0x331536a9,0x520e,0x4034,{0x85,0x5c,0x13,0x58,0xc4,0x3d,0xb1,0x80}}

typedef enum efi_hii_fixture_kind{
	EFI_HII_FIXTURE_APP,
	EFI_HII_FIXTURE_DRIVER,
}efi_hii_fixture_kind;

typedef struct efi_hii_fixture_contract{
	uintn_t entries;
	uintn_t unloads;
	uintn_t notified;
	uintn_t notify_errors;
	efi_handle image;
	void*resource;
}efi_hii_fixture_contract;

#endif
#endif
