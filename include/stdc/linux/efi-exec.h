/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef LINUX_EFI_EXEC_H
#define LINUX_EFI_EXEC_H

#include<stdint.h>
#include<sys/ioctl.h>

#define AUX_EFI_CONTROL_VERSION 1U
#define AUX_EFI_LIST_MAX 64U
#define AUX_EFI_PATH_MAX 1024U
#define AUX_EFI_ARGUMENT_BYTES 2048U

typedef enum aux_efi_domain_state{
	AUX_EFI_DOMAIN_LIVE=0,
	AUX_EFI_DOMAIN_DYING=1,
	AUX_EFI_DOMAIN_DEAD=2,
	AUX_EFI_DOMAIN_UNKNOWN=UINT32_MAX,
}aux_efi_domain_state;

typedef enum aux_efi_execution_level{
	AUX_EFI_EXECUTION_AUTO=0,
	AUX_EFI_EXECUTION_EL0=1,
	AUX_EFI_EXECUTION_EL1=2,
	AUX_EFI_EXECUTION_NATIVE=3,
	AUX_EFI_EXECUTION_UNKNOWN=UINT32_MAX,
}aux_efi_execution_level;

typedef struct aux_efi_domain_info{
	uint64_t id;
	uint64_t generation;
	uint64_t physical_start;
	uint64_t pages;
	uint64_t free_pages;
	uint64_t memory_generation;
	uint32_t state;
	uint32_t execution;
}aux_efi_domain_info;

#define AUX_EFI_RESERVE_ALL UINT32_MAX

typedef struct aux_efi_domain_request{
	uint32_t version;
	uint32_t execution;
	uint32_t reserve_order;
	/* MiB claimed up front; the memory map then offers only that.
	 * AUX_EFI_RESERVE_ALL claims all free RAM but a host margin. */
	uint32_t reserve_mib;
	uint64_t id;
	uint64_t generation;
	aux_efi_domain_info info;
}aux_efi_domain_request;

typedef struct aux_efi_list_request{
	uint32_t version;
	uint32_t capacity;
	uint32_t count;
	uint32_t reserved;
	uint64_t cursor;
	uint64_t next;
	aux_efi_domain_info domains[AUX_EFI_LIST_MAX];
}aux_efi_list_request;

typedef struct aux_efi_run_request{
	uint32_t version;
	uint32_t arguments_size;
	uint64_t id;
	uint64_t generation;
	uint64_t status;
	int32_t exit_code;
	uint32_t status_valid;
	char path[AUX_EFI_PATH_MAX];
	char arguments[AUX_EFI_ARGUMENT_BYTES];
}aux_efi_run_request;

#define AUX_EFI_CREATE _IOWR('E',0x60,aux_efi_domain_request)
#define AUX_EFI_QUERY _IOWR('E',0x61,aux_efi_domain_request)
#define AUX_EFI_DESTROY _IOWR('E',0x62,aux_efi_domain_request)
#define AUX_EFI_LIST _IOWR('E',0x63,aux_efi_list_request)
#define AUX_EFI_RUN _IOWR('E',0x64,aux_efi_run_request)
#define AUX_EFI_TERMINATE _IOWR('E',0x65,aux_efi_domain_request)

_Static_assert(sizeof(aux_efi_domain_info)==56,"EFI control domain layout");
_Static_assert(sizeof(aux_efi_domain_request)==88,"EFI control request layout");
_Static_assert(sizeof(aux_efi_list_request)==3616,"EFI control list layout");
_Static_assert(sizeof(aux_efi_run_request)==3112,"EFI control run layout");

#endif
