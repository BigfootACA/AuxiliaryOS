/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_DRIVER_SUPPORTED_EFI_VERSION_H
#define EFI_DRIVER_SUPPORTED_EFI_VERSION_H

#include"../efi_types.h"
#include"../efi_status.h"

#define EFI_DRIVER_SUPPORTED_EFI_VERSION_PROTOCOL_GUID \
	{0x5c198761,0x16a8,0x4e69,{0x97,0x2c,0x89,0xd6,0x79,0x54,0xf8,0x1d}}

typedef struct efi_driver_supported_efi_version_protocol{
	uint32_t length;
	uint32_t firmware_version;
}efi_driver_supported_efi_version_protocol;

extern const efi_guid gEfiDriverSupportedEfiVersionProtocolGuid;

#endif
