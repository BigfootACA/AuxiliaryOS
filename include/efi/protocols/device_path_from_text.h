// SPDX-License-Identifier: LGPL-3.0-or-later

#ifndef EFI_DEVICE_PATH_FROM_TEXT_H
#define EFI_DEVICE_PATH_FROM_TEXT_H
#include"device_path.h"
#define EFI_DEVICE_PATH_FROM_TEXT_PROTOCOL_GUID {0x05C99A21,0xC70F,0x4AD2,{0x8A,0x5F,0x35,0xDF,0x33,0x43,0xF5,0x1E}}
typedef efi_device_path_protocol*(efiapi*efi_device_path_from_text_node)(const char16*text);
typedef efi_device_path_protocol*(efiapi*efi_device_path_from_text_path)(const char16*text);
typedef struct efi_device_path_from_text_protocol{
	efi_device_path_from_text_node convert_text_to_device_node;
	efi_device_path_from_text_path convert_text_to_device_path;
}efi_device_path_from_text_protocol;
extern const efi_guid gEfiDevicePathFromTextProtocolGuid;
#endif
