/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_DECOMPRESS_PROVIDER_PRIVATE_H
#define KERNEL_UEFI_DECOMPRESS_PROVIDER_PRIVATE_H

#include"../provider-private.h"
#include<efi/protocols/decompress.h>
#include<efi/protocols/guided_section_extraction.h>
#include<kernel/firmware/efi-protocol.h>
#include<uefi-decompress.h>

typedef enum efi_decompress_method{
	EFI_DECOMPRESS_GET_INFO,
	EFI_DECOMPRESS_DECODE,
	EFI_DECOMPRESS_CRC32,
	EFI_DECOMPRESS_TIANO,
	EFI_DECOMPRESS_METHOD_COUNT,
}efi_decompress_method;

typedef struct efi_decompress_state{
	efi_domain*domain;
	uintn_t backing;
	uintn_t stubs;
	uintn_t handle;
	void*workspace;
	size_t workspace_size;
}efi_decompress_state;

typedef struct efi_decompress_io_context{
	efi_domain*domain;
	uintn_t source;
	size_t source_size;
	uintn_t destination;
	size_t destination_size;
}efi_decompress_io_context;

extern efi_status efi_decompress_header(efi_domain*domain,uintn_t source,size_t size,size_t*destination);
extern efi_status efi_decompress_buffer(
	efi_decompress_state*state,uintn_t source,size_t size,uintn_t destination,size_t capacity,uefi_compression_format format
);
extern efi_status efi_guided_builtin(efi_decompress_state*state,efi_decompress_method method,const uint64_t*args);

#endif
