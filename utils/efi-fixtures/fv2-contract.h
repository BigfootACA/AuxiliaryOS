/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_FV2_CONTRACT_H
#define EFI_FIXTURE_FV2_CONTRACT_H

#include<efi/efi_spec.h>
#include<efi/protocols/firmware_volume2.h>
#include<efi/protocols/loaded_image.h>
#include<efi/protocols/device_path.h>
#include<limits.h>

#define EFI_FV2_FIXTURE_FILE_GUID {0x103c17ea,0x9e53,0x42be,{0xab,0xa7,0xf1,0x53,0x84,0xa6,0xa7,0x39}}
#define EFI_FV2_HOOK_PROTOCOL_GUID {0x52d2a7d6,0x7244,0x49a8,{0x91,0x70,0xcc,0x3a,0x8c,0x99,0x2b,0xfd}}

typedef enum efi_fv2_fixture_mode{
	FV2_FIXTURE_FORWARD,
	FV2_FIXTURE_INVALID_BUFFER,
	FV2_FIXTURE_OBJECT_BUFFER,
	FV2_FIXTURE_ZERO_SIZE,
	FV2_FIXTURE_OVERSIZE,
	FV2_FIXTURE_REMOVE,
	FV2_FIXTURE_REPLACE,
	FV2_FIXTURE_PATH_CHANGE,
	FV2_FIXTURE_UNLOAD,
	FV2_FIXTURE_AUTH_FAILED,
	FV2_FIXTURE_AUTH_NONE,
	FV2_FIXTURE_AUTH_SIGNED_NOT_TESTED,
	FV2_FIXTURE_FAULT,
}efi_fv2_fixture_mode;

typedef struct efi_fv2_fixture_control{
	efi_fv2_fixture_mode mode;
	unsigned calls;
	efi_status mutation_status;
	efi_handle driver;
	efi_handle volume_handle;
	efi_firmware_volume2_protocol*volume;
	efi_firmware_volume2_protocol replacement;
	efi_device_path_protocol*path;
	void*allocation;
}efi_fv2_fixture_control;

#endif
