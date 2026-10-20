/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_FIRMWARE_VOLUME2_H
#define EFI_PROTOCOL_FIRMWARE_VOLUME2_H

#include<efi/pi_firmware.h>
#include<efi/efi_status.h>

#define EFI_FIRMWARE_VOLUME2_PROTOCOL_GUID {0x220e73b6,0x6bdb,0x4413,{0x84,0x05,0xb9,0x74,0xb1,0x08,0x61,0x9a}}

typedef enum efi_fv2_attribute{
	EFI_FV2_READ_DISABLE_CAP=0x01,
	EFI_FV2_READ_ENABLE_CAP=0x02,
	EFI_FV2_READ_STATUS=0x04,
	EFI_FV2_WRITE_DISABLE_CAP=0x08,
	EFI_FV2_WRITE_ENABLE_CAP=0x10,
	EFI_FV2_WRITE_STATUS=0x20,
	EFI_FV2_LOCK_CAP=0x40,
	EFI_FV2_LOCK_STATUS=0x80,
	EFI_FV2_WRITE_POLICY_RELIABLE=0x100,
	EFI_FV2_READ_LOCK_CAP=0x1000,
	EFI_FV2_READ_LOCK_STATUS=0x2000,
	EFI_FV2_WRITE_LOCK_CAP=0x4000,
	EFI_FV2_WRITE_LOCK_STATUS=0x8000,
	EFI_FV2_ALIGNMENT=0x1f0000,
}efi_fv2_attribute;

typedef enum efi_fv_write_policy{
	EFI_FV_UNRELIABLE_WRITE,
	EFI_FV_RELIABLE_WRITE,
}efi_fv_write_policy;

typedef struct efi_fv_write_file_data{
	const efi_guid*name;
	uint8_t type;
	uint32_t attributes;
	const void*buffer;
	uint32_t size;
}efi_fv_write_file_data;

typedef struct efi_firmware_volume2_protocol efi_firmware_volume2_protocol;
typedef efi_status(efiapi*efi_fv_get_attributes)(const efi_firmware_volume2_protocol*protocol,uint64_t*attributes);
typedef efi_status(efiapi*efi_fv_set_attributes)(const efi_firmware_volume2_protocol*protocol,uint64_t*attributes);
typedef efi_status(efiapi*efi_fv_read_file)(
	const efi_firmware_volume2_protocol*protocol,const efi_guid*name,void**buffer,uintn_t*size,
	uint8_t*type,uint32_t*attributes,uint32_t*authentication
);
typedef efi_status(efiapi*efi_fv_read_section)(
	const efi_firmware_volume2_protocol*protocol,const efi_guid*name,uint8_t type,uintn_t instance,
	void**buffer,uintn_t*size,uint32_t*authentication
);
typedef efi_status(efiapi*efi_fv_write_file)(
	const efi_firmware_volume2_protocol*protocol,uint32_t count,efi_fv_write_policy policy,const efi_fv_write_file_data*files
);
typedef efi_status(efiapi*efi_fv_next_file)(
	const efi_firmware_volume2_protocol*protocol,void*key,uint8_t*type,efi_guid*name,uint32_t*attributes,uintn_t*size
);
typedef efi_status(efiapi*efi_fv_get_info)(
	const efi_firmware_volume2_protocol*protocol,const efi_guid*type,uintn_t*size,void*buffer
);
typedef efi_status(efiapi*efi_fv_set_info)(
	const efi_firmware_volume2_protocol*protocol,const efi_guid*type,uintn_t size,const void*buffer
);

struct efi_firmware_volume2_protocol{
	efi_fv_get_attributes get_attributes;
	efi_fv_set_attributes set_attributes;
	efi_fv_read_file read_file;
	efi_fv_read_section read_section;
	efi_fv_write_file write_file;
	efi_fv_next_file next_file;
	uint32_t key_size;
	efi_handle parent;
	efi_fv_get_info get_info;
	efi_fv_set_info set_info;
};

static_assert(sizeof(efi_fv_write_policy)==sizeof(uint32_t),"FV write policy ABI");
static_assert(offsetof(efi_fv_write_file_data,attributes)==sizeof(void*)+sizeof(uint32_t),"FV write attributes ABI");
static_assert(offsetof(efi_firmware_volume2_protocol,key_size)==6*sizeof(void*),"FV2 key size ABI");
static_assert(offsetof(efi_firmware_volume2_protocol,parent)==7*sizeof(void*),"FV2 parent handle ABI");
static_assert(sizeof(efi_firmware_volume2_protocol)==10*sizeof(void*),"FV2 interface ABI");
extern const efi_guid gEfiFirmwareVolume2ProtocolGuid;

#endif
