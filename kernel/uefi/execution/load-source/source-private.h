/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_LOAD_SOURCE_PRIVATE_H
#define KERNEL_UEFI_LOAD_SOURCE_PRIVATE_H

#include"../execution-private.h"
#include"../../domain/memory-region.h"
#include<efi/protocols/load_file.h>
#include<efi/protocols/firmware_volume2.h>
#include<efi/protocols/simple_filesystem.h>
#include<efi/guids/file_info.h>

#define EFI_IMAGE_SOURCE_LIMIT (64U*1024U*1024U)
#define EFI_IMAGE_SOURCE_RETRIES 8U
#define EFI_IMAGE_FILE_INFO_LIMIT (1024U*1024U)

typedef enum efi_image_source_kind{
	EFI_IMAGE_SOURCE_FILESYSTEM,
	EFI_IMAGE_SOURCE_LOAD_FILE2,
	EFI_IMAGE_SOURCE_LOAD_FILE,
	EFI_IMAGE_SOURCE_FIRMWARE_VOLUME,
}efi_image_source_kind;

typedef enum efi_image_source_phase{
	EFI_SOURCE_OPEN_VOLUME,
	EFI_SOURCE_OPEN_FILE,
	EFI_SOURCE_GET_INFO,
	EFI_SOURCE_READ_FILE,
	EFI_SOURCE_CLOSE_FILE,
	EFI_SOURCE_CLOSE_ROOT,
	EFI_SOURCE_QUERY_LOAD_FILE,
	EFI_SOURCE_READ_LOAD_FILE,
	EFI_SOURCE_READ_FV_SECTION,
	EFI_SOURCE_READ_TE_SECTION,
}efi_image_source_phase;

typedef struct efi_image_source_parameters{
	uintn_t root;
	uintn_t file;
	uintn_t size;
	efi_guid info_guid;
	uint32_t authentication;
}efi_image_source_parameters;

typedef struct efi_image_source_operation{
	efi_domain*domain;
	efi_image_record*parent;
	efi_image_record*provider;
	efi_protocol_view source;
	efi_guid protocol;
	efi_image_source_kind kind;
	efi_image_source_phase phase;
	void*path;
	size_t path_size;
	size_t matched;
	uintn_t output;
	uintn_t parameters;
	uintn_t argument_path;
	size_t path_pages;
	uintn_t filename;
	size_t filename_pages;
	efi_memory_region*buffer;
	efi_memory_region*information;
	uintn_t root;
	uintn_t file;
	size_t size;
	size_t read;
	unsigned attempts;
	efi_status result;
	bool boot_policy;
	bool closing;
}efi_image_source_operation;

extern const efi_guest_call_ops efi_image_source_ops;
extern void efi_image_source_release(void*data);
extern void efi_image_source_finish(efi_execution*image,cpu_context*context,efi_image_source_operation*operation,efi_status status);
extern void efi_image_source_finish_bytes(
	efi_execution*image,cpu_context*context,efi_image_source_operation*operation,efi_status status,const void*bytes,size_t size
);
extern efi_status efi_image_source_call(
	efi_execution*image,task*owner,cpu_context*context,efi_image_source_operation*operation,
	uintn_t function,const uintn_t*args,unsigned count
);
extern void efi_image_source_advance(efi_execution*image,task*owner,cpu_context*context,void*data,efi_status status);
extern efi_status efi_image_source_filesystem_prepare(efi_image_source_operation*operation);
extern void efi_image_source_filesystem_begin(efi_execution*image,task*owner,cpu_context*context,efi_image_source_operation*operation);
extern void efi_image_source_filesystem(efi_execution*image,task*owner,cpu_context*context,efi_image_source_operation*operation,efi_status status);
extern void efi_image_source_loadfile(efi_execution*image,task*owner,cpu_context*context,efi_image_source_operation*operation,efi_status status);
extern efi_status efi_image_source_fv_begin(efi_execution*image,task*owner,cpu_context*context,efi_image_source_operation*operation);
extern void efi_image_source_fv(efi_execution*image,task*owner,cpu_context*context,efi_image_source_operation*operation,efi_status status);
extern efi_status efi_image_source_region(efi_image_source_operation*operation,efi_memory_region**region,size_t size);
extern void efi_image_source_fallback(
	efi_execution*image,task*owner,cpu_context*context,efi_image_source_operation*operation,efi_status status
);

#endif
