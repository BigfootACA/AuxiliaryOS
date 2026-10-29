/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROVIDER_DXE_DISPATCH_PRIVATE_H
#define KERNEL_UEFI_PROVIDER_DXE_DISPATCH_PRIVATE_H

#include"dxe-private.h"
#include<efi/protocols/security_arch.h>
#include<efi/protocols/device_path.h>

typedef enum dxe_dispatch_phase{
	DXE_SCAN_APRIORI,
	DXE_SCAN_NEXT,
	DXE_SCAN_DEPENDENCY,
	DXE_READ_IMAGE,
	DXE_READ_TE,
	DXE_READ_VOLUME,
	DXE_AUTHENTICATE,
	DXE_START_IMAGE,
	DXE_NOTIFY,
}dxe_dispatch_phase;

typedef struct dxe_dispatch_parameters{
	uint8_t key[EFI_DXE_KEY_LIMIT];
	uint8_t type;
	efi_guid name;
	uint32_t attributes;
	uint32_t authentication;
	uintn_t size;
	uintn_t buffer;
	uintn_t image;
}dxe_dispatch_parameters;

typedef struct dxe_dispatch_operation{
	efi_dxe_state*state;
	efi_protocol_view*volumes;
	size_t count;
	size_t cursor;
	unsigned scanned;
	unsigned rounds;
	uintn_t parameters;
	efi_guid*apriori;
	size_t apriori_count;
	efi_image_record*producer;
	efi_protocol_view security;
	efi_protocol_view path_view;
	dxe_dispatch_phase phase;
	efi_dxe_driver*driver;
	void*path;
	size_t path_size;
	size_t matched;
	uintn_t guest_path;
	size_t guest_path_pages;
	void*bytes;
	size_t bytes_size;
	uintn_t*children;
	size_t child_count;
	size_t child_capacity;
	unsigned instance;
	bool ran;
	bool round_ran;
	uint64_t scan_sequence;
}dxe_dispatch_operation;

extern efi_status efi_dxe_dispatch_scan(efi_provider_call*call,dxe_dispatch_operation*operation);
extern efi_status efi_dxe_dispatch_advance(efi_provider_call*call,dxe_dispatch_operation*operation);
extern efi_status efi_dxe_dispatch_call(
	efi_provider_call*call,dxe_dispatch_operation*operation,uintn_t function,const uintn_t*args,unsigned count
);
extern bool efi_dxe_volume_unchanged(efi_dxe_state*state,const efi_protocol_view*view);
extern efi_status efi_dxe_read_section(
	efi_provider_call*call,dxe_dispatch_operation*operation,const efi_protocol_view*view,const efi_guid*name,efi_section_type type
);
extern efi_status efi_dxe_take_pool(dxe_dispatch_operation*operation,void**bytes,size_t*size,uint32_t*authentication);
extern void efi_dxe_drop_pool(dxe_dispatch_operation*operation);
extern efi_status efi_dxe_scan_resume(efi_provider_call*call,dxe_dispatch_operation*operation,efi_status status);

#endif
