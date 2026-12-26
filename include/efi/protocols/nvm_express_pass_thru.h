/* SPDX-License-Identifier: BSD-2-Clause-Patent */

#ifndef EFI_PROTOCOL_NVM_EXPRESS_PASS_THRU_H
#define EFI_PROTOCOL_NVM_EXPRESS_PASS_THRU_H

#include<efi/efi_types.h>
#include<efi/efi_status.h>
#include<efi/protocols/device_path.h>

#define EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL_GUID {0x52c78312,0x8edc,0x4233,{0x98,0xf2,0x1a,0x1a,0xa5,0xe3,0x88,0xa5}}
#define EFI_NVM_EXPRESS_ATTRIBUTES_PHYSICAL 0x0001U
#define EFI_NVM_EXPRESS_ATTRIBUTES_LOGICAL 0x0002U
#define EFI_NVM_EXPRESS_ATTRIBUTES_NONBLOCKIO 0x0004U
#define EFI_NVM_EXPRESS_ATTRIBUTES_CMD_SET_NVM 0x0008U
#define EFI_NVM_EXPRESS_ADMIN_QUEUE 0U
#define EFI_NVM_EXPRESS_IO_QUEUE 1U
#define EFI_NVM_EXPRESS_CDW2_VALID 0x01U
#define EFI_NVM_EXPRESS_CDW3_VALID 0x02U
#define EFI_NVM_EXPRESS_CDW10_VALID 0x04U
#define EFI_NVM_EXPRESS_CDW11_VALID 0x08U
#define EFI_NVM_EXPRESS_CDW12_VALID 0x10U
#define EFI_NVM_EXPRESS_CDW13_VALID 0x20U
#define EFI_NVM_EXPRESS_CDW14_VALID 0x40U
#define EFI_NVM_EXPRESS_CDW15_VALID 0x80U

typedef struct efi_nvm_express_pass_thru efi_nvm_express_pass_thru;
typedef struct efi_nvm_express_mode{
	uint32_t attributes;
	uint32_t io_align;
	uint32_t nvme_version;
}efi_nvm_express_mode;

typedef struct efi_nvm_express_command{
	uint32_t cdw0;
	uint8_t flags;
	uint8_t reserved[3];
	uint32_t nsid;
	uint32_t cdw2;
	uint32_t cdw3;
	uint32_t cdw10;
	uint32_t cdw11;
	uint32_t cdw12;
	uint32_t cdw13;
	uint32_t cdw14;
	uint32_t cdw15;
}efi_nvm_express_command;

typedef struct efi_nvm_express_completion{
	uint32_t dw0;
	uint32_t dw1;
	uint32_t dw2;
	uint32_t dw3;
}efi_nvm_express_completion;

typedef struct efi_nvm_express_packet{
	uint64_t command_timeout;
	void*transfer_buffer;
	uint32_t transfer_length;
	void*metadata_buffer;
	uint32_t metadata_length;
	uint8_t queue_type;
	efi_nvm_express_command*nvme_cmd;
	efi_nvm_express_completion*nvme_completion;
}efi_nvm_express_packet;

typedef efi_status(efiapi*efi_nvm_express_pass_thru_send)(
	efi_nvm_express_pass_thru*this,uint32_t namespace_id,
	efi_nvm_express_packet*packet,efi_event event
);
typedef efi_status(efiapi*efi_nvm_express_get_next_namespace)(
	efi_nvm_express_pass_thru*this,uint32_t*namespace_id
);
typedef efi_status(efiapi*efi_nvm_express_build_device_path)(
	efi_nvm_express_pass_thru*this,uint32_t namespace_id,
	efi_device_path_protocol**path
);
typedef efi_status(efiapi*efi_nvm_express_get_namespace)(
	efi_nvm_express_pass_thru*this,efi_device_path_protocol*path,
	uint32_t*namespace_id
);
struct efi_nvm_express_pass_thru{
	efi_nvm_express_mode*mode;
	efi_nvm_express_pass_thru_send pass_thru;
	efi_nvm_express_get_next_namespace get_next_namespace;
	efi_nvm_express_build_device_path build_device_path;
	efi_nvm_express_get_namespace get_namespace;
};

extern const efi_guid gEfiNvmExpressPassThruProtocolGuid;

static_assert(sizeof(efi_nvm_express_mode)==12,"NVM Express mode ABI");
static_assert(offsetof(efi_nvm_express_mode,attributes)==0,"NVM Express attributes ABI");
static_assert(offsetof(efi_nvm_express_mode,io_align)==4,"NVM Express alignment ABI");
static_assert(offsetof(efi_nvm_express_mode,nvme_version)==8,"NVM Express version ABI");
static_assert(sizeof(efi_nvm_express_command)==44,"NVM Express command ABI");
static_assert(offsetof(efi_nvm_express_command,cdw0)==0,"NVM Express CDW0 ABI");
static_assert(offsetof(efi_nvm_express_command,flags)==4,"NVM Express flags ABI");
static_assert(offsetof(efi_nvm_express_command,reserved)==5,"NVM Express command padding ABI");
static_assert(offsetof(efi_nvm_express_command,nsid)==8,"NVM Express NSID ABI");
static_assert(offsetof(efi_nvm_express_command,cdw2)==12,"NVM Express CDW2 ABI");
static_assert(offsetof(efi_nvm_express_command,cdw3)==16,"NVM Express CDW3 ABI");
static_assert(offsetof(efi_nvm_express_command,cdw10)==20,"NVM Express CDW10 ABI");
static_assert(offsetof(efi_nvm_express_command,cdw11)==24,"NVM Express CDW11 ABI");
static_assert(offsetof(efi_nvm_express_command,cdw12)==28,"NVM Express CDW12 ABI");
static_assert(offsetof(efi_nvm_express_command,cdw13)==32,"NVM Express CDW13 ABI");
static_assert(offsetof(efi_nvm_express_command,cdw14)==36,"NVM Express CDW14 ABI");
static_assert(offsetof(efi_nvm_express_command,cdw15)==40,"NVM Express CDW15 ABI");
static_assert(sizeof(efi_nvm_express_completion)==16,"NVM Express completion ABI");
static_assert(offsetof(efi_nvm_express_completion,dw0)==0,"NVM Express DW0 ABI");
static_assert(offsetof(efi_nvm_express_completion,dw1)==4,"NVM Express DW1 ABI");
static_assert(offsetof(efi_nvm_express_completion,dw2)==8,"NVM Express DW2 ABI");
static_assert(offsetof(efi_nvm_express_completion,dw3)==12,"NVM Express DW3 ABI");
/*
 * UEFI Specification v2.10, Section 14.9 (EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL
 * and EFI_NVM_EXPRESS_PASS_THRU_COMMAND_PACKET) and Section 2.3.1 (natural C
 * struct alignment):
 *   - 64-bit (WORD_SIZE == 8): packet offsets 0/8/16/24/32/36/40/48 -> 56B;
 *     protocol table has 5 pointers -> 40B.
 *   - 32-bit (WORD_SIZE == 4): packet offsets 0/8/12/16/20/24/28/32 with 4B
 *     tail pad to 8-byte CommandTimeout alignment -> 40B;
 *     protocol table has 5 pointers -> 20B.
 */
#if WORD_SIZE == 8
static_assert(sizeof(efi_nvm_express_packet)==56,"NVM Express packet ABI");
static_assert(offsetof(efi_nvm_express_packet,command_timeout)==0,"NVM Express timeout ABI");
static_assert(offsetof(efi_nvm_express_packet,transfer_buffer)==8,"NVM Express transfer buffer ABI");
static_assert(offsetof(efi_nvm_express_packet,transfer_length)==16,"NVM Express transfer length ABI");
static_assert(offsetof(efi_nvm_express_packet,metadata_buffer)==24,"NVM Express metadata buffer ABI");
static_assert(offsetof(efi_nvm_express_packet,metadata_length)==32,"NVM Express metadata length ABI");
static_assert(offsetof(efi_nvm_express_packet,queue_type)==36,"NVM Express queue type ABI");
static_assert(offsetof(efi_nvm_express_packet,nvme_cmd)==40,"NVM Express command pointer ABI");
static_assert(offsetof(efi_nvm_express_packet,nvme_completion)==48,"NVM Express completion pointer ABI");
static_assert(sizeof(efi_nvm_express_pass_thru)==40,"NVM Express protocol ABI");
static_assert(offsetof(efi_nvm_express_pass_thru,mode)==0,"NVM Express mode pointer ABI");
static_assert(offsetof(efi_nvm_express_pass_thru,pass_thru)==8,"NVM Express PassThru ABI");
static_assert(offsetof(efi_nvm_express_pass_thru,get_next_namespace)==16,"NVM Express namespace enumeration ABI");
static_assert(offsetof(efi_nvm_express_pass_thru,build_device_path)==24,"NVM Express path builder ABI");
static_assert(offsetof(efi_nvm_express_pass_thru,get_namespace)==32,"NVM Express path parser ABI");
#else
static_assert(sizeof(efi_nvm_express_packet)==40,"NVM Express packet ABI");
static_assert(offsetof(efi_nvm_express_packet,command_timeout)==0,"NVM Express timeout ABI");
static_assert(offsetof(efi_nvm_express_packet,transfer_buffer)==8,"NVM Express transfer buffer ABI");
static_assert(offsetof(efi_nvm_express_packet,transfer_length)==12,"NVM Express transfer length ABI");
static_assert(offsetof(efi_nvm_express_packet,metadata_buffer)==16,"NVM Express metadata buffer ABI");
static_assert(offsetof(efi_nvm_express_packet,metadata_length)==20,"NVM Express metadata length ABI");
static_assert(offsetof(efi_nvm_express_packet,queue_type)==24,"NVM Express queue type ABI");
static_assert(offsetof(efi_nvm_express_packet,nvme_cmd)==28,"NVM Express command pointer ABI");
static_assert(offsetof(efi_nvm_express_packet,nvme_completion)==32,"NVM Express completion pointer ABI");
static_assert(sizeof(efi_nvm_express_pass_thru)==20,"NVM Express protocol ABI");
static_assert(offsetof(efi_nvm_express_pass_thru,mode)==0,"NVM Express mode pointer ABI");
static_assert(offsetof(efi_nvm_express_pass_thru,pass_thru)==4,"NVM Express PassThru ABI");
static_assert(offsetof(efi_nvm_express_pass_thru,get_next_namespace)==8,"NVM Express namespace enumeration ABI");
static_assert(offsetof(efi_nvm_express_pass_thru,build_device_path)==12,"NVM Express path builder ABI");
static_assert(offsetof(efi_nvm_express_pass_thru,get_namespace)==16,"NVM Express path parser ABI");
#endif

#endif
