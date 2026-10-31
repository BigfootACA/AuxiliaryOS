// SPDX-License-Identifier: LGPL-3.0-or-later

#ifndef EFI_DEBUG_IMAGE_INFO_H
#define EFI_DEBUG_IMAGE_INFO_H
#include<efi/efi_types.h>
#define EFI_DEBUG_IMAGE_INFO_TABLE_GUID {0x49152E77,0x1ADA,0x4764,{0xB7,0xA2,0x7A,0xFE,0xFE,0xD9,0x5E,0x8B}}
#define EFI_DEBUG_IMAGE_INFO_UPDATE_IN_PROGRESS 1U
#define EFI_DEBUG_IMAGE_INFO_TABLE_MODIFIED 2U
#define EFI_DEBUG_IMAGE_INFO_TYPE_NORMAL 1U
typedef struct efi_debug_image_info_normal{
	uint32_t image_info_type;
	uintn_t loaded_image_protocol_instance;
	uintn_t image_handle;
}efi_debug_image_info_normal;
typedef struct efi_debug_image_info{
	uint32_t image_info_type;
	uintn_t loaded_image_protocol_instance;
	uintn_t image_handle;
}efi_debug_image_info;
typedef struct efi_debug_image_info_table_header{
	uint32_t update_status;
	uint32_t table_size;
	uintn_t efi_debug_image_info_table;
}efi_debug_image_info_table_header;
#endif
