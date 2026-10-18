/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROVIDER_MEMORY_ATTRIBUTE_PRIVATE_H
#define KERNEL_UEFI_PROVIDER_MEMORY_ATTRIBUTE_PRIVATE_H

#include"../provider-private.h"
#include<efi/protocols/memory_attribute.h>
#include<kernel/firmware/efi-memory-attribute.h>
#include<kernel/firmware/efi-protocol.h>

typedef enum efi_memory_attribute_method{
	EFI_MEMORY_ATTRIBUTE_GET,
	EFI_MEMORY_ATTRIBUTE_SET_BITS,
	EFI_MEMORY_ATTRIBUTE_CLEAR_BITS,
	EFI_MEMORY_ATTRIBUTE_METHOD_COUNT,
}efi_memory_attribute_method;

typedef struct efi_memory_attribute_state{
	uintn_t backing;
	uintn_t stubs;
	uintn_t handle;
}efi_memory_attribute_state;

#endif
