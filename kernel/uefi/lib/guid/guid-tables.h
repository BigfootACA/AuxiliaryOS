#ifndef KERNEL_UEFI_LIB_GUID_GUID_TABLES_H
#define KERNEL_UEFI_LIB_GUID_GUID_TABLES_H

#include<assert.h>
#include<defines.h>
#include<stdint.h>
#include<limits.h>
#include<kernel/core/kernel.h>
#include<value.h>
#include<efi/efi_types.h>

extern const efi_guid_name efi_guid_table[];
extern const efi_guid_name efi_firmware_guid_table[];
extern const efi_guid_name efi_platform_guid_table[];

#endif
