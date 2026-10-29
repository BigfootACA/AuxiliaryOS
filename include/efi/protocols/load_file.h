/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_LOAD_FILE_H
#define EFI_PROTOCOL_LOAD_FILE_H

#include<efi/efi_types.h>
#include<efi/efi_status.h>
#include<efi/protocols/device_path.h>

#define EFI_LOAD_FILE_PROTOCOL_GUID {0x56ec3091,0x954c,0x11d2,{0x8e,0x3f,0x00,0xa0,0xc9,0x69,0x72,0x3b}}
#define EFI_LOAD_FILE2_PROTOCOL_GUID {0x4006c0c1,0xfcb3,0x403e,{0x99,0x6d,0x4a,0x6c,0x87,0x24,0xe0,0x6d}}
#define LINUX_EFI_INITRD_MEDIA_GUID {0x5568e427,0x68fc,0x4f3d,{0xac,0x74,0xca,0x55,0x52,0x31,0xcc,0x68}}

typedef struct efi_load_file_protocol efi_load_file_protocol;
typedef efi_load_file_protocol efi_load_file2_protocol;
typedef efi_status(efiapi*efi_load_file)(
	efi_load_file_protocol*protocol,efi_device_path_protocol*path,bool boot_policy,uintn_t*size,void*buffer
);

struct efi_load_file_protocol{
	efi_load_file load_file;
};

extern const efi_guid gEfiLoadFileProtocolGuid;
extern const efi_guid gEfiLoadFile2ProtocolGuid;

static_assert(sizeof(efi_load_file_protocol)==sizeof(void*),"UEFI LoadFile ABI");

#endif
