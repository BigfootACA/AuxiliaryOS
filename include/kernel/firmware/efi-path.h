/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_EFI_PATH_H
#define KERNEL_FIRMWARE_EFI_PATH_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<efi/protocols/device_path.h>

#define EFI_PATH_MAX_BYTES (1024U*1024U)

extern int efi_utf8_to_utf16(const char*source,char16*destination,size_t capacity,size_t*units);
extern int efi_path_validate(const void*path,size_t limit,size_t*size,bool*multiple);
extern int efi_path_validate_node(const void*node,size_t size);
extern int efi_path_file(const char*path,uint64_t base,uint64_t size,void**result,size_t*length);
extern int efi_load_options(char*const argv[],char16**result,size_t*length);

#endif
