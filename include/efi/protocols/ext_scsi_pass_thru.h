/* SPDX-License-Identifier: BSD-2-Clause-Patent */

#ifndef EFI_PROTOCOL_EXT_SCSI_PASS_THRU_H
#define EFI_PROTOCOL_EXT_SCSI_PASS_THRU_H

#include<efi/efi_types.h>
#include<efi/efi_status.h>
#include<efi/protocols/device_path.h>

#define EFI_EXT_SCSI_PASS_THRU_PROTOCOL_GUID {0x143b7632,0xb81b,0x4cb7,{0xab,0xd3,0xb6,0x25,0xa5,0xb9,0xbf,0xfe}}
#define EFI_EXT_SCSI_TARGET_BYTES 16U
#define EFI_EXT_SCSI_ATTRIBUTES_PHYSICAL 0x0001U
#define EFI_EXT_SCSI_ATTRIBUTES_LOGICAL 0x0002U
#define EFI_EXT_SCSI_ATTRIBUTES_NONBLOCKIO 0x0004U
#define EFI_EXT_SCSI_DATA_DIRECTION_READ 0U
#define EFI_EXT_SCSI_DATA_DIRECTION_WRITE 1U
#define EFI_EXT_SCSI_DATA_DIRECTION_BIDIRECTIONAL 2U

typedef struct efi_ext_scsi_pass_thru efi_ext_scsi_pass_thru;

typedef struct efi_ext_scsi_pass_thru_mode{
	uint32_t adapter_id;
	uint32_t attributes;
	uint32_t io_align;
}efi_ext_scsi_pass_thru_mode;

typedef struct efi_ext_scsi_request_packet{
	uint64_t timeout;
	void*in_data_buffer;
	void*out_data_buffer;
	void*sense_data;
	void*cdb;
	uint32_t in_transfer_length;
	uint32_t out_transfer_length;
	uint8_t cdb_length;
	uint8_t data_direction;
	uint8_t host_adapter_status;
	uint8_t target_status;
	uint8_t sense_data_length;
}efi_ext_scsi_request_packet;

typedef efi_status(efiapi*efi_ext_scsi_pass_thru_send)(
	efi_ext_scsi_pass_thru*this,uint8_t*target,uint64_t lun,
	efi_ext_scsi_request_packet*packet,efi_event event
);
typedef efi_status(efiapi*efi_ext_scsi_get_next_target_lun)(
	efi_ext_scsi_pass_thru*this,uint8_t**target,uint64_t*lun
);
typedef efi_status(efiapi*efi_ext_scsi_build_device_path)(
	efi_ext_scsi_pass_thru*this,uint8_t*target,uint64_t lun,
	efi_device_path_protocol**path
);
typedef efi_status(efiapi*efi_ext_scsi_get_target_lun)(
	efi_ext_scsi_pass_thru*this,efi_device_path_protocol*path,
	uint8_t**target,uint64_t*lun
);
typedef efi_status(efiapi*efi_ext_scsi_reset_channel)(efi_ext_scsi_pass_thru*this);
typedef efi_status(efiapi*efi_ext_scsi_reset_target_lun)(
	efi_ext_scsi_pass_thru*this,uint8_t*target,uint64_t lun
);
typedef efi_status(efiapi*efi_ext_scsi_get_next_target)(
	efi_ext_scsi_pass_thru*this,uint8_t**target
);

struct efi_ext_scsi_pass_thru{
	efi_ext_scsi_pass_thru_mode*mode;
	efi_ext_scsi_pass_thru_send pass_thru;
	efi_ext_scsi_get_next_target_lun get_next_target_lun;
	efi_ext_scsi_build_device_path build_device_path;
	efi_ext_scsi_get_target_lun get_target_lun;
	efi_ext_scsi_reset_channel reset_channel;
	efi_ext_scsi_reset_target_lun reset_target_lun;
	efi_ext_scsi_get_next_target get_next_target;
};

extern const efi_guid gEfiExtScsiPassThruProtocolGuid;

static_assert(sizeof(efi_ext_scsi_pass_thru_mode)==12,"ExtSCSI mode ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru_mode,adapter_id)==0,"ExtSCSI adapter id ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru_mode,attributes)==4,"ExtSCSI attributes ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru_mode,io_align)==8,"ExtSCSI alignment ABI");
/*
 * UEFI Specification v2.10, Section 14.7 (EFI_EXT_SCSI_PASS_THRU_PROTOCOL and
 * EFI_EXT_SCSI_PASS_THRU_SCSI_REQUEST_PACKET) and Section 2.3.1 (natural C
 * struct alignment):
 *   - 64-bit (WORD_SIZE == 8): UINT64 Timeout at 0, 4 pointers at 8/16/24/32,
 *     2 * UINT32 at 40/44, 5 * UINT8 at 48..52, 3B tail pad -> 56 bytes;
 *     protocol table has 8 pointers -> 64 bytes.
 *   - 32-bit (WORD_SIZE == 4): UINT64 Timeout at 0, 4 pointers at 8/12/16/20,
 *     2 * UINT32 at 24/28, 5 * UINT8 at 32..36, 3B tail pad -> 40 bytes;
 *     protocol table has 8 pointers -> 32 bytes.
 */
#if WORD_SIZE == 8
static_assert(sizeof(efi_ext_scsi_request_packet)==56,"ExtSCSI packet ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,timeout)==0,"ExtSCSI timeout ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,in_data_buffer)==8,"ExtSCSI input buffer ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,out_data_buffer)==16,"ExtSCSI output buffer ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,sense_data)==24,"ExtSCSI sense buffer ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,cdb)==32,"ExtSCSI CDB ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,in_transfer_length)==40,"ExtSCSI input length ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,out_transfer_length)==44,"ExtSCSI output length ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,cdb_length)==48,"ExtSCSI CDB length ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,data_direction)==49,"ExtSCSI direction ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,host_adapter_status)==50,"ExtSCSI adapter status ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,target_status)==51,"ExtSCSI target status ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,sense_data_length)==52,"ExtSCSI sense length ABI");
static_assert(sizeof(efi_ext_scsi_pass_thru)==64,"ExtSCSI protocol ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru,mode)==0,"ExtSCSI mode pointer ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru,pass_thru)==8,"ExtSCSI PassThru ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru,get_next_target_lun)==16,"ExtSCSI target enumeration ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru,build_device_path)==24,"ExtSCSI path builder ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru,get_target_lun)==32,"ExtSCSI path parser ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru,reset_channel)==40,"ExtSCSI channel reset ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru,reset_target_lun)==48,"ExtSCSI target reset ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru,get_next_target)==56,"ExtSCSI target enumeration ABI");
#else
static_assert(sizeof(efi_ext_scsi_request_packet)==40,"ExtSCSI packet ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,timeout)==0,"ExtSCSI timeout ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,in_data_buffer)==8,"ExtSCSI input buffer ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,out_data_buffer)==12,"ExtSCSI output buffer ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,sense_data)==16,"ExtSCSI sense buffer ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,cdb)==20,"ExtSCSI CDB ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,in_transfer_length)==24,"ExtSCSI input length ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,out_transfer_length)==28,"ExtSCSI output length ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,cdb_length)==32,"ExtSCSI CDB length ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,data_direction)==33,"ExtSCSI direction ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,host_adapter_status)==34,"ExtSCSI adapter status ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,target_status)==35,"ExtSCSI target status ABI");
static_assert(offsetof(efi_ext_scsi_request_packet,sense_data_length)==36,"ExtSCSI sense length ABI");
static_assert(sizeof(efi_ext_scsi_pass_thru)==32,"ExtSCSI protocol ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru,mode)==0,"ExtSCSI mode pointer ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru,pass_thru)==4,"ExtSCSI PassThru ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru,get_next_target_lun)==8,"ExtSCSI target enumeration ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru,build_device_path)==12,"ExtSCSI path builder ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru,get_target_lun)==16,"ExtSCSI path parser ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru,reset_channel)==20,"ExtSCSI channel reset ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru,reset_target_lun)==24,"ExtSCSI target reset ABI");
static_assert(offsetof(efi_ext_scsi_pass_thru,get_next_target)==28,"ExtSCSI target enumeration ABI");
#endif

#endif
