#ifndef KERNEL_UEFI_LIB_GUID_GUID_TABLES_H
#define KERNEL_UEFI_LIB_GUID_GUID_TABLES_H

#include<assert.h>
#include<defines.h>
#include<stdint.h>
#include<limits.h>
#include<kernel/core/kernel.h>
#include<value.h>
#include<efi/efi_types.h>
#include<kernel/core/initdata.h>

typedef struct efi_guid_namespace{
	const char*name;
	const efi_guid_name*entries;
}efi_guid_namespace;

#if defined(INITDATA)&&defined(HAVE_initdata_type)
#define REGISTER_UEFI_GUID_NAMESPACE(_namespace) \
	INITDATA(efi_guid_namespace_##_namespace,INITDATA_UEFI_GUID_NAMESPACE,&(_namespace))
#endif

extern const efi_guid_name efi_guid_table[];
extern const efi_guid_name efi_firmware_guid_table[];
extern const efi_guid_name efi_platform_guid_table[];

#endif
