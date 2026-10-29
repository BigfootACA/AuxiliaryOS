/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_DOMAIN_VARIABLE_STORE_H
#define KERNEL_UEFI_DOMAIN_VARIABLE_STORE_H

#include<efi/efi_status.h>
#include<efi/efi_types.h>
#include<kernel/firmware/efi-variable.h>

#define EFI_VARIABLE_STORE_SLOT_COUNT 2
#define EFI_VARIABLE_STORE_MAGIC UINT32_C(0x56454649)
#define EFI_VARIABLE_STORE_VERSION 2U
#define EFI_VARIABLE_STORE_HEADER_SIZE 256U

typedef struct efi_variable_store_header{
	uint32_t magic;
	uint16_t version;
	uint16_t reserved;
	uint64_t generation;
	uint32_t payload_checksum;
	uint32_t header_checksum;
	uint8_t trailer[EFI_VARIABLE_STORE_HEADER_SIZE-24U];
}efi_variable_store_header;

typedef struct efi_variable_store_record{
	uint32_t magic;
	uint16_t version;
	uint16_t reserved;
	uint32_t attributes;
	uint32_t name_bytes;
	uint32_t data_bytes;
	efi_guid guid;
	uint32_t checksum;
}efi_variable_store_record;

extern int efi_variable_store_open(efi_domain*domain,const char*directory,const char*base);
extern void efi_variable_store_close(efi_domain*domain);
extern efi_status efi_variable_store_load(efi_domain*domain);
extern efi_status efi_variable_store_commit(efi_domain*domain,uint64_t generation);

#endif
