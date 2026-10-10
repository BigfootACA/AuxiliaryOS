/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_EDID_CONTRACT_H
#define EFI_FIXTURE_EDID_CONTRACT_H

#include<efi/efi_spec.h>
#include<efi/protocols/edid.h>
#include<efi/protocols/graphics_output.h>
#include<efi/protocols/loaded_image.h>

#define EFI_EDID_FIXTURE_GUID {0x1c50f908,0xf3b5,0x4cb2,{0x83,0x7a,0x58,0x08,0xa7,0xb9,0x62,0x5b}}
#define EFI_EDID_FIXTURE_SIGNATURE UINT64_C(0x4544494446495854)

typedef enum efi_edid_fixture_mode{
	EFI_EDID_FIXTURE_VALID,
	EFI_EDID_FIXTURE_DONT_OVERRIDE,
	EFI_EDID_FIXTURE_UNSUPPORTED,
	EFI_EDID_FIXTURE_BAD_CHECKSUM,
	EFI_EDID_FIXTURE_FOREIGN,
	EFI_EDID_FIXTURE_DELAY,
	EFI_EDID_FIXTURE_FAULT,
}efi_edid_fixture_mode;

typedef struct efi_edid_fixture_contract{
	uint64_t signature;
	efi_system_table*system;
	efi_handle driver;
	efi_handle output;
	uintn_t calls;
	uintn_t errors;
	uintn_t foreign;
	uintn_t allocated;
	efi_edid_fixture_mode mode;
	bool entered;
	bool release;
}efi_edid_fixture_contract;

typedef struct efi_edid_fixture_marker{
	uint64_t signature;
	efi_edid_fixture_contract*contract;
}efi_edid_fixture_marker;

#endif
