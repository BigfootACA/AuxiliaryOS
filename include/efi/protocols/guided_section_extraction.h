/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_GUIDED_SECTION_EXTRACTION_H
#define EFI_PROTOCOL_GUIDED_SECTION_EXTRACTION_H

#include<efi/pi_firmware.h>
#include<efi/efi_status.h>

#define EFI_CRC32_GUIDED_SECTION_EXTRACTION_GUID {0xfc1bcdb0,0x7d31,0x49aa,{0x93,0x6a,0xa4,0x60,0x0d,0x9d,0xd0,0x83}}
#define EFI_TIANO_CUSTOM_DECOMPRESS_GUID {0xa31280ad,0x481e,0x41b6,{0x95,0xe8,0x12,0x7f,0x4c,0x98,0x47,0x79}}

typedef struct efi_guided_section_extraction_protocol efi_guided_section_extraction_protocol;
typedef efi_status(efiapi*efi_extract_guided_section)(
	const efi_guided_section_extraction_protocol*protocol,const void*input,void**output,uintn_t*size,uint32_t*authentication
);

struct efi_guided_section_extraction_protocol{
	efi_extract_guided_section extract_section;
};

static_assert(sizeof(efi_guided_section_extraction_protocol)==sizeof(void*),"PI guided extraction protocol ABI");
extern const efi_guid gEfiCrc32GuidedSectionExtractionGuid;
extern const efi_guid gTianoCustomDecompressGuid;

#endif
