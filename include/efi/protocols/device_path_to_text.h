// SPDX-License-Identifier: LGPL-3.0-or-later

#ifndef EFI_DEVICE_PATH_TO_TEXT_H
#define EFI_DEVICE_PATH_TO_TEXT_H
#include"device_path.h"
#define EFI_DEVICE_PATH_TO_TEXT_PROTOCOL_GUID {0x8B843E20,0x8132,0x4852,{0x90,0xCC,0x55,0x1A,0x4E,0x4A,0x7F,0x1C}}
typedef char16*(efiapi*efi_device_path_to_text_node)(const efi_device_path_protocol*node,bool display_only,bool allow_shortcuts);
typedef char16*(efiapi*efi_device_path_to_text_path)(const efi_device_path_protocol*path,bool display_only,bool allow_shortcuts);
typedef struct efi_device_path_to_text_protocol{
	efi_device_path_to_text_node convert_device_node_to_text;
	efi_device_path_to_text_path convert_device_path_to_text;
}efi_device_path_to_text_protocol;
extern const efi_guid gEfiDevicePathToTextProtocolGuid;
#endif
