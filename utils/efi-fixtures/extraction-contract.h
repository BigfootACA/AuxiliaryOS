/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_EXTRACTION_FIXTURE_CONTRACT_H
#define EFI_EXTRACTION_FIXTURE_CONTRACT_H

#include<efi/efi_spec.h>
#include<efi/protocols/decompress.h>
#include<efi/protocols/guided_section_extraction.h>
#include<efi/protocols/firmware_volume2.h>
#include<efi/protocols/loaded_image.h>
#include<limits.h>

#define EFI_EXTRACT_CONTROL_GUID {0x8f650df5,0x0f24,0x453a,{0x96,0xc1,0x88,0x8e,0x10,0xc7,0xd4,0x49}}
#define EFI_EXTRACT_CUSTOM_GUID {0x9396acbc,0xef4f,0x40d4,{0xa4,0x3a,0xd0,0xc7,0xa3,0xdd,0xb5,0xe1}}
#define EFI_EXTRACT_STD_FILE_GUID {0x2b85345a,0x79bd,0x46b4,{0x80,0xca,0x50,0x40,0x4f,0xd7,0xec,0x11}}
#define EFI_EXTRACT_CRC_FILE_GUID {0x2b85345a,0x79bd,0x46b4,{0x80,0xca,0x50,0x40,0x4f,0xd7,0xec,0x12}}
#define EFI_EXTRACT_TIANO_FILE_GUID {0x2b85345a,0x79bd,0x46b4,{0x80,0xca,0x50,0x40,0x4f,0xd7,0xec,0x13}}
#define EFI_EXTRACT_CUSTOM_FILE_GUID {0x2b85345a,0x79bd,0x46b4,{0x80,0xca,0x50,0x40,0x4f,0xd7,0xec,0x14}}

typedef enum extraction_fixture_mode{
	EXTRACTION_NORMAL,
	EXTRACTION_NESTED,
	EXTRACTION_UNLOAD,
	EXTRACTION_BAD_POOL,
	EXTRACTION_BAD_SIZE,
	EXTRACTION_BAD_AUTH,
	EXTRACTION_UNINSTALL,
	EXTRACTION_REINSTALL,
	EXTRACTION_INPUT_FAULT,
	EXTRACTION_REMOVE_VOLUME,
}extraction_fixture_mode;

typedef struct extraction_fixture_control{
	extraction_fixture_mode mode;
	unsigned info_calls;
	unsigned decode_calls;
	unsigned crc_calls;
	unsigned tiano_calls;
	unsigned custom_calls[2];
	bool nested;
	efi_status action_status;
	efi_status removal_status;
	volatile uint32_t phase;
	efi_handle image;
	efi_handle volume_handle;
	efi_firmware_volume2_protocol*volume;
	efi_handle custom_handles[2];
	efi_guided_section_extraction_protocol*custom[2];
	efi_guided_section_extraction_protocol replacement;
	unsigned changed;
}extraction_fixture_control;

#endif
