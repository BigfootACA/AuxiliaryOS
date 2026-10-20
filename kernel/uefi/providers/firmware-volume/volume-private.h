/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_FV_PROVIDER_PRIVATE_H
#define KERNEL_UEFI_FV_PROVIDER_PRIVATE_H

#include"../provider-private.h"
#include"../call-private.h"
#include"../../dxe/firmware-private.h"
#include"../../domain/memory-region.h"
#include<kernel/firmware/efi-volume.h>
#include<kernel/firmware/efi-protocol.h>
#include<efi/protocols/firmware_volume2.h>
#include<efi/protocols/device_path.h>

#define EFI_FV_VOLUME_LIMIT 64U
#define EFI_FV_PATH_OFFSET sizeof(efi_firmware_volume2_protocol)

typedef enum efi_fv_method{
	EFI_FV_GET_ATTRIBUTES,
	EFI_FV_SET_ATTRIBUTES,
	EFI_FV_READ_FILE,
	EFI_FV_READ_SECTION,
	EFI_FV_WRITE_FILE,
	EFI_FV_NEXT_FILE,
	EFI_FV_GET_INFO,
	EFI_FV_SET_INFO,
	EFI_FV_METHOD_COUNT,
}efi_fv_method;

typedef struct efi_fv_cursor{
	uintn_t volume;
	uintn_t index;
}efi_fv_cursor;

typedef struct efi_fv_device{
	list node;
	efi_fv_view view;
	efi_memory_region*memory;
	uintn_t backing;
	uintn_t parent;
	uint64_t attributes;
	size_t charged;
	bool present;
}efi_fv_device;

typedef struct efi_fv_state{
	efi_domain*domain;
	list*volumes;
	uintn_t stubs;
	size_t count;
	size_t bytes;
}efi_fv_state;

extern efi_fv_device*efi_fv_device_find(efi_fv_state*state,uintn_t backing);
extern bool efi_fv_device_live(efi_fv_state*state,const efi_fv_device*device);
extern efi_status efi_fv_provider_read(efi_fv_state*state,efi_fv_device*device,efi_fv_method method,const uint64_t*args);
extern efi_status efi_fv_provider_next(efi_fv_state*state,efi_fv_device*device,const uint64_t*args);

#endif
