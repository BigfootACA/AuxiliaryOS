/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _AUX_EFI_H
#define _AUX_EFI_H

#include<stdint.h>
#include<aux/permissions.h>
#define AUX_EFI_BUS_PATH "/kernel/efi"
#define AUX_EFI_LIST_MAX 64U
#define AUX_EFI_PATH_MAX 1024U
#define AUX_EFI_ARGUMENT_BYTES 2048U
#define AUX_EFI_RESET_DATA_MAX 256U
#define AUX_EFI_VM_RAM_ORDER_MAX 19U
#define AUX_EFI_VM_BOOT_DISK_MAX 256U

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

typedef enum aux_efi_handoff_mode{
	AUX_EFI_HANDOFF_KEXEC,
	AUX_EFI_HANDOFF_VM,
}aux_efi_handoff_mode;

typedef struct aux_efi_domain_info{
	uint64_t id;
	uint64_t generation;
	uint64_t physical_start;
	uint64_t pages;
	uint64_t free_pages;
	uint64_t memory_generation;
	uint32_t state;
	uint32_t execution;
	uint32_t handoff;
}aux_efi_domain_info;

typedef struct aux_efi_domain_request{
	uint32_t execution;
	uint32_t reserve_order;
	uint32_t handoff;
	uint64_t id;
	uint64_t timeout_ms;
	uint64_t generation;
	aux_efi_domain_info info;
	char boot_disk[AUX_EFI_VM_BOOT_DISK_MAX];
}aux_efi_domain_request;

typedef struct aux_efi_list_request{
	uint32_t capacity;
	uint32_t count;
	uint64_t cursor;
	uint64_t next;
	aux_efi_domain_info domains[AUX_EFI_LIST_MAX];
}aux_efi_list_request;

typedef enum aux_efi_dma_handoff{
	AUX_EFI_DMA_HANDOFF_DEFAULT,
	AUX_EFI_DMA_HANDOFF_IDENTITY,
	AUX_EFI_DMA_HANDOFF_UNMAP,
}aux_efi_dma_handoff;

typedef struct aux_efi_run_request{
	uint32_t arguments_size;
	aux_efi_dma_handoff dma_handoff;
	/* The image carries a boot debugger that drives the USB debug port itself. */
	uint32_t debug_yield;
	/* Return to a test runner instead of performing the requested platform reset. */
	uint32_t reset_to_runner;
	/* Refuse to start the image when the memory map has more descriptors; 0 for no limit. */
	uint32_t memory_map_limit;
	uint64_t id;
	uint64_t generation;
	uint64_t status;
	int32_t exit_code;
	uint32_t status_valid;
	uint32_t exit_data_size;
	char exit_data[256];
	uint32_t reset_requested;
	uint32_t reset_type;
	uint64_t reset_status;
	uint32_t reset_data_size;
	char reset_data[AUX_EFI_RESET_DATA_MAX];
	int32_t initrd_fd;
	uint32_t has_initrd;
	int32_t image_fd;
	uint32_t has_image;
	char path[AUX_EFI_PATH_MAX];
	char arguments[AUX_EFI_ARGUMENT_BYTES];
}aux_efi_run_request;

#ifdef USER
extern int aux_efi_create(int bus,aux_efi_domain_request*request);
extern int aux_efi_query(int bus,aux_efi_domain_request*request);
extern int aux_efi_destroy(int bus,aux_efi_domain_request*request);
extern int aux_efi_terminate(int bus,aux_efi_domain_request*request);
extern int aux_efi_list(int bus,aux_efi_list_request*request);
extern int aux_efi_run(int bus,aux_efi_run_request*request);
extern int aux_efi_run_streams(int bus,aux_efi_run_request*request,const int streams[3]);
#endif

#endif
