/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_EFI_VARIABLE_H
#define KERNEL_FIRMWARE_EFI_VARIABLE_H

#include<efi/efi_types.h>
#include<efi/efi_status.h>
#include<kernel/firmware/efi-domain.h>

#define EFI_VARIABLE_NAME_MAX 256U
#define EFI_VARIABLE_DATA_MAX (64U*1024U)
#define EFI_VARIABLE_STORAGE_MAX (1024U*1024U)

/* Kernel-only transaction callback: variable bytes are private until success.
 * Runs under variable_lock and must not reenter EFI variable services. */
typedef efi_status(*efi_variable_update_fn)(void*bytes,size_t size,void*context);
/* Visits immutable Runtime-accessible values under the variable lock.
 * The visitor must not allocate, sleep or reenter variable services. */
typedef efi_status(*efi_variable_snapshot_fn)(const efi_variable_item*item,void*context);

typedef struct efi_variable_state{
	uint64_t generation;
	size_t storage_used;
	bool read_only;
}efi_variable_state;

/* The execution bridge copies guest buffers before calling these helpers. */
extern efi_status efi_variable_get(efi_domain*domain,const char16*name,const efi_guid*guid,uint32_t*attributes,uintn_t*size,void*data);
extern efi_status efi_variable_set(efi_domain*domain,const char16*name,const efi_guid*guid,uint32_t attributes,uintn_t size,const void*data);
extern efi_status efi_variable_update(
	efi_domain*domain,const char16*name,const efi_guid*guid,uint32_t attributes,uintn_t size,efi_variable_update_fn update,void*context
);
extern efi_status efi_variable_next(efi_domain*domain,uintn_t*size,char16*name,efi_guid*guid);
extern efi_status efi_variable_query(efi_domain*domain,uint32_t attributes,uint64_t*max,uint64_t*remaining,uint64_t*variable_max);
extern efi_status efi_variable_snapshot_runtime(efi_domain*domain,efi_variable_snapshot_fn visitor,void*context,size_t*storage_used);
extern efi_status efi_variable_snapshot_all(efi_domain*domain,efi_variable_snapshot_fn visitor,void*context,size_t*storage_used);
extern efi_status efi_variable_get_state(efi_domain*domain,efi_variable_state*state);
extern efi_status efi_variables_attach_store(efi_domain*domain,const char*directory,const char*base);
extern efi_status efi_variables_attach_default_store(efi_domain*domain);
extern void efi_variables_detach_store(efi_domain*domain);
extern efi_status efi_variables_commit(efi_domain*domain,uint64_t generation);
extern void efi_variables_freeze(efi_domain*domain);
extern void efi_variables_thaw(efi_domain*domain);
extern void efi_variables_mark_read_only(efi_domain*domain);
extern efi_status efi_variables_seed_globals(efi_domain*domain);
extern efi_status efi_variables_seed_image(efi_domain*domain,const void*path,size_t path_size);

#endif
