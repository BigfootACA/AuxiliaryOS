/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_RETAINED_PRIVATE_H
#define KERNEL_UEFI_RETAINED_PRIVATE_H

#include"image/retained-state.h"
#include<kernel/mm/pinned.h>
#include<kernel/firmware/efi-domain.h>

typedef struct efi_retained_runtime{
	mm_pinned_region*image;
	mm_pinned_region*code;
	mm_pinned_region*dispatch;
#if defined(CONFIG_SELFTEST)
	mm_pinned_region*thunks;
#endif
	mm_pinned_region*data;
	mm_pinned_region*variable_blocks[EFI_RETAINED_VARIABLE_BLOCK_COUNT];
	uintn_t variable_kernel_pages[EFI_RETAINED_VARIABLE_PAGE_COUNT];
	void*code_alias;
	efi_retained_state*state;
	uint64_t dispatcher;
}efi_retained_runtime;

/* The service body and Runtime entry stubs are read-only executable. Their
 * mutable targets live in a separate RW/NX page converted before the public
 * table is published. The EBS adapter retains every mapped resource. */
extern efi_retained_runtime*efi_retained_create(void);
extern efi_retained_runtime*efi_retained_create_range(uintn_t minimum,uintn_t maximum);
extern void efi_retained_destroy(efi_retained_runtime*runtime);
extern void efi_retained_fault_sync(efi_retained_runtime*runtime);
extern efi_status efi_retained_refresh(efi_retained_runtime*runtime,efi_domain*domain,efi_clock_counter source);
extern uintn_t efi_retained_wrapper(efi_retained_runtime*runtime,efi_retained_method method);
/* Overwrite a snapshotted variable's data in place, same size, without allocating. */
extern efi_status efi_retained_rewrite_variable(efi_retained_runtime*runtime,const efi_guid*guid,const char16*name,
	const void*data,size_t size);
extern uintn_t efi_retained_vectors(efi_retained_runtime*runtime);
#if defined(CONFIG_SELFTEST)
extern efi_status efi_retained_invoke(
	efi_retained_runtime*runtime,efi_retained_method method,uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4
);
#endif

#endif
