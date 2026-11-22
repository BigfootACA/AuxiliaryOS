/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_DT_FIXUP_H
#define EFI_PROTOCOL_DT_FIXUP_H

#include<efi/efi_types.h>
#include<efi/efi_status.h>

#define EFI_DT_FIXUP_PROTOCOL_GUID \
	{0xe617d64c,0xfe08,0x46da,{0xf4,0xdc,0xbb,0xd5,0x87,0x0c,0x73,0x00}}
#define EFI_DT_FIXUP_PROTOCOL_REVISION UINT64_C(0x00010000)
#define EFI_DT_APPLY_FIXUPS 1U
#define EFI_DT_RESERVE_MEMORY 2U
#define EFI_DT_INSTALL_TABLE 4U

typedef struct efi_dt_fixup_protocol efi_dt_fixup_protocol;
typedef efi_status efiapi efi_dt_fixup_t(
	efi_dt_fixup_protocol*protocol,void*tree,uintn_t*size,uint32_t flags
);

struct efi_dt_fixup_protocol{
	uint64_t revision;
	efi_dt_fixup_t*fixup;
};

extern const efi_guid gEfiDtFixupProtocolGuid;

#endif
