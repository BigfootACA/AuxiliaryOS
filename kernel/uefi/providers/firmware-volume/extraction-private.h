/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_FV_EXTRACTION_PRIVATE_H
#define KERNEL_UEFI_FV_EXTRACTION_PRIVATE_H

#include"volume-private.h"
#include"../../execution/execution-private.h"
#include<efi/protocols/decompress.h>
#include<efi/protocols/guided_section_extraction.h>

typedef enum fv_extract_kind{
	FV_EXTRACT_STANDARD,
	FV_EXTRACT_GUIDED,
}fv_extract_kind;

typedef enum fv_extract_phase{
	FV_EXTRACT_INITIAL,
	FV_EXTRACT_GET_INFO,
	FV_EXTRACT_DECOMPRESS,
	FV_EXTRACT_GUID,
	FV_EXTRACT_READY,
}fv_extract_phase;

typedef struct fv_extract_entry{
	struct fv_extract_entry*next;
	fv_extract_kind kind;
	fv_extract_phase phase;
	const void*source;
	size_t source_size;
	size_t expected;
	efi_guid guid;
	efi_protocol_view protocol;
	void*bytes;
	size_t size;
	size_t charge;
	uint32_t authentication;
	efi_image_record*producers[2];
	unsigned producer_count;
}fv_extract_entry;

typedef struct fv_extract_parameters{
	uint32_t destination_size;
	uint32_t scratch_size;
	uintn_t buffer;
	uintn_t size;
	uint32_t authentication;
}fv_extract_parameters;

typedef struct fv_extract_operation{
	efi_fv_state*state;
	efi_fv_device*device;
	efi_fv_snapshot*snapshot;
	const efi_fv_file*file;
	efi_fv_read_output output;
	fv_extract_entry*entries;
	fv_extract_entry*pending;
	size_t count;
	efi_memory_region*input;
	uintn_t parameters;
	uintn_t destination;
	uintn_t scratch;
	uint32_t destination_size;
	uint32_t scratch_size;
	efi_section_type type;
	size_t instance;
}fv_extract_operation;

#endif
