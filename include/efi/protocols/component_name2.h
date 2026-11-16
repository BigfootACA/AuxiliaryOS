/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_WRAPPER_COMPONENT_NAME2_H
#define EFI_WRAPPER_COMPONENT_NAME2_H

#include"../efi_types.h"
#include"../efi_status.h"

#define EFI_COMPONENT_NAME2_PROTOCOL_GUID {0x6a7a5cff,0xe8d9,0x4f70,{0xba,0xda,0x75,0xab,0x30,0x25,0xce,0x14}}

typedef struct efi_component_name2_protocol efi_component_name2_protocol;
typedef efi_status(efiapi*efi_component_name2_get_driver_name)(
	efi_component_name2_protocol*protocol,char8*language,char16**name
);
typedef efi_status(efiapi*efi_component_name2_get_controller_name)(
	efi_component_name2_protocol*protocol,efi_handle controller,efi_handle child,
	char8*language,char16**name
);
struct efi_component_name2_protocol{
	efi_component_name2_get_driver_name get_driver_name;
	efi_component_name2_get_controller_name get_controller_name;
	char8*supported_languages;
};

extern const efi_guid gEfiComponentName2ProtocolGuid;

#endif
