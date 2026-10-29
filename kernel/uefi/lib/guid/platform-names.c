#include<stddef.h>
#include"platform-guid-list.h"
#include"guid-tables.h"

#define DECLARE_GUID(_name) extern const efi_guid _name;
EFI_PLATFORM_GUID_LIST(DECLARE_GUID)
#undef DECLARE_GUID

#define GUID_NAME(_name){#_name,&_name},
const efi_guid_name efi_platform_guid_table[]={
	EFI_PLATFORM_GUID_LIST(GUID_NAME)
	{NULL,NULL},
};
#undef GUID_NAME

static const efi_guid_namespace platform_guid_namespace={
	.name="platform",
	.entries=efi_platform_guid_table,
};

REGISTER_UEFI_GUID_NAMESPACE(platform_guid_namespace);
