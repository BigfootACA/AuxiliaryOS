// SPDX-License-Identifier: LGPL-3.0-or-later
#ifndef KERNEL_UEFI_DEVICE_PATH_PROVIDER_PRIVATE_H
#define KERNEL_UEFI_DEVICE_PATH_PROVIDER_PRIVATE_H
#define DEVICE_PATH_UTILITIES_METHOD_COUNT 8
#define DEVICE_PATH_TO_TEXT_METHOD_COUNT 2
#define DEVICE_PATH_FROM_TEXT_METHOD_COUNT 2
#include<kernel/firmware/efi-domain.h>
extern efi_status efi_device_path_call(efi_domain*domain,unsigned method,const uint64_t*args,uintn_t*result);
extern efi_status efi_device_path_invoke_result(efi_domain*domain,unsigned method,const uint64_t*args,uintn_t*result);
#endif
