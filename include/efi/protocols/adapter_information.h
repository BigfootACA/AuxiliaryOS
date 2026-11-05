/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_ADAPTER_INFORMATION_H
#define EFI_PROTOCOL_ADAPTER_INFORMATION_H

#include<efi/efi_types.h>
#include<efi/efi_status.h>

#define EFI_ADAPTER_INFORMATION_PROTOCOL_GUID {0xe5dd1403,0xd622,0xc24e,{0x84,0x88,0xc7,0x1b,0x17,0xf5,0xe8,0x02}}
#define EFI_ADAPTER_INFO_MEDIA_STATE_GUID {0xd7c74207,0xa831,0x4a26,{0xb1,0xf5,0xd1,0x93,0x06,0x5c,0xe8,0xb6}}
#define EFI_ADAPTER_INFO_MEDIA_TYPE_GUID {0x8484472f,0x71ec,0x411a,{0xb3,0x9c,0x62,0xcd,0x94,0xd9,0x91,0x6e}}

typedef struct efi_adapter_information_protocol efi_adapter_information_protocol;

typedef struct efi_adapter_info_media_state{
	efi_status media_state;
}efi_adapter_info_media_state;

typedef struct efi_adapter_info_media_type{
	uint8_t media_type;
}efi_adapter_info_media_type;

typedef efi_status(efiapi*efi_adapter_info_get_info)(
	efi_adapter_information_protocol *protocol,efi_guid *type,void **block,uintn_t *size
);
typedef efi_status(efiapi*efi_adapter_info_set_info)(
	efi_adapter_information_protocol *protocol,efi_guid *type,void *block,uintn_t size
);
typedef efi_status(efiapi*efi_adapter_info_get_supported_types)(
	efi_adapter_information_protocol *protocol,efi_guid **types,uintn_t *count
);

struct efi_adapter_information_protocol{
	efi_adapter_info_get_info get_information;
	efi_adapter_info_set_info set_information;
	efi_adapter_info_get_supported_types get_supported_types;
};

_Static_assert(sizeof(efi_adapter_information_protocol)==3*sizeof(void*),"EFI adapter information protocol ABI");
extern const efi_guid gEfiAdapterInformationProtocolGuid;
extern const efi_guid gEfiAdapterInfoMediaStateGuid;
extern const efi_guid gEfiAdapterInfoMediaTypeGuid;

#endif
