#include<stddef.h>
#include"guid-tables.h"
#include"protocol-guid-list.h"

#define DECLARE_GUID(_name) extern const efi_guid _name;
EFI_PROTOCOL_GUID_LIST(DECLARE_GUID)
#undef DECLARE_GUID

#define GUID_NAME(_name){#_name,&_name},
const efi_guid_name efi_guid_table[]={
	EFI_PROTOCOL_GUID_LIST(GUID_NAME)
	{NULL,NULL},
};
#undef GUID_NAME

static const efi_guid_namespace protocol_guid_namespace={
	.name="protocol",
	.entries=efi_guid_table,
};

REGISTER_UEFI_GUID_NAMESPACE(protocol_guid_namespace);
