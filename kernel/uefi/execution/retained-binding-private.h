/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_EXECUTION_RETAINED_BINDING_PRIVATE_H
#define KERNEL_UEFI_EXECUTION_RETAINED_BINDING_PRIVATE_H

#include"retained-binding.h"
#include"execution-private.h"
#include"../domain/attachment.h"
#include"../domain/memory-region.h"
#include"../retained/retained-private.h"

typedef enum efi_retained_binding_phase{
	EFI_RETAINED_BINDING_PREPARED,
	EFI_RETAINED_BINDING_ARMED,
	EFI_RETAINED_BINDING_ACTIVE,
}efi_retained_binding_phase;

struct efi_retained_binding{
	efi_domain_attachment attachment;
	efi_domain*domain;
	efi_retained_runtime*runtime;
	efi_memory_region*regions[4+EFI_RETAINED_VARIABLE_BLOCK_COUNT];
	efi_retained_binding_phase phase;
	efi_system_table*system_alias;
	efi_runtime_services*runtime_alias;
	void*stubs_alias;
	uint32_t original_stub_prot;
	uint64_t arena_generation;
	bool stubs_prepared;
	bool held;
	bool map_overflow;
};

extern efi_status efi_retained_binding_tables(efi_retained_binding*binding);

#endif
