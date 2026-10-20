/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_DECOMPRESS_H
#define EFI_PROTOCOL_DECOMPRESS_H

#include<efi/efi_types.h>
#include<efi/efi_status.h>

#define EFI_DECOMPRESS_PROTOCOL_GUID {0xd8117cfe,0x94a6,0x11d4,{0x9a,0x3a,0x00,0x90,0x27,0x3f,0xc1,0x4d}}

typedef struct efi_decompress_protocol efi_decompress_protocol;
typedef efi_status(efiapi*efi_decompress_get_info)(
	efi_decompress_protocol*protocol,void*source,uint32_t source_size,uint32_t*destination_size,uint32_t*scratch_size
);
typedef efi_status(efiapi*efi_decompress_decode)(
	efi_decompress_protocol*protocol,void*source,uint32_t source_size,void*destination,uint32_t destination_size,
	void*scratch,uint32_t scratch_size
);

struct efi_decompress_protocol{
	efi_decompress_get_info get_info;
	efi_decompress_decode decompress;
};

static_assert(sizeof(efi_decompress_protocol)==2*sizeof(void*),"UEFI Decompress protocol ABI");
extern const efi_guid gEfiDecompressProtocolGuid;

#endif
