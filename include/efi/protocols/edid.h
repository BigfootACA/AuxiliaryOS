/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_EDID_H
#define EFI_PROTOCOL_EDID_H

#include<efi/efi_types.h>
#include<efi/efi_status.h>

#define EFI_EDID_DISCOVERED_PROTOCOL_GUID {0x1c0c34f6,0xd380,0x41fa,{0xa0,0x49,0x8a,0xd0,0x6c,0x1a,0x66,0xaa}}
#define EFI_EDID_ACTIVE_PROTOCOL_GUID {0xbd8c1056,0x9f36,0x44ec,{0x92,0xa8,0xa6,0x33,0x7f,0x81,0x79,0x86}}
#define EFI_EDID_OVERRIDE_PROTOCOL_GUID {0x48ecb431,0xfb72,0x45c0,{0xa9,0x22,0xf4,0x58,0xfe,0x04,0x0b,0xd5}}
#define EFI_EDID_OVERRIDE_DONT_OVERRIDE 0x01U
#define EFI_EDID_OVERRIDE_ENABLE_HOT_PLUG 0x02U

typedef struct efi_edid_data_protocol{
	uint32_t size;
	uint8_t*edid;
}efi_edid_data_protocol;
typedef efi_edid_data_protocol efi_edid_discovered_protocol;
typedef efi_edid_data_protocol efi_edid_active_protocol;

typedef struct efi_edid_override_protocol efi_edid_override_protocol;
typedef efi_status(efiapi*efi_edid_get_edid)(
	efi_edid_override_protocol*protocol,efi_handle*child,uint32_t*attributes,uintn_t*size,uint8_t**edid
);
struct efi_edid_override_protocol{
	efi_edid_get_edid get_edid;
};

extern const efi_guid gEfiEdidDiscoveredProtocolGuid;
extern const efi_guid gEfiEdidActiveProtocolGuid;
extern const efi_guid gEfiEdidOverrideProtocolGuid;

#if __SIZEOF_POINTER__ == 8
static_assert(sizeof(efi_edid_data_protocol)==16,"UEFI EDID data ABI");
static_assert(offsetof(efi_edid_data_protocol,edid)==8,"UEFI EDID pointer alignment");
static_assert(sizeof(efi_edid_override_protocol)==8,"UEFI EDID Override ABI");
#endif

#endif
