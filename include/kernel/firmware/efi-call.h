/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef EFI_FIRMWARE_CALL_H
#define EFI_FIRMWARE_CALL_H
#include<efi/efi_spec.h>
/* All native firmware callers share mapping and runtime serialization here. */
extern efi_status efi_firmware_variable_get(const char16*name,const efi_guid*guid,uint32_t*attrs,uintn_t*size,void*data);
extern efi_status efi_firmware_variable_set(const char16*name,const efi_guid*guid,uint32_t attrs,uintn_t size,const void*data);
extern efi_status efi_firmware_variable_next(uintn_t*size,char16*name,efi_guid*guid);
#endif
