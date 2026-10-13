//
// Created by bigfoot on 2023/6/14.
//

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<limits.h>
#include<errno.h>
#include<kernel/core/kernel.h>
#include<value.h>
#include<efi/efi_spec.h>

void*uefi_get_cfg_table(efi_system_table*st,const efi_guid*guid){
	if(unlikely(!st||!guid))EPRET(EINVAL);
	for(uintn_t i=0;i<st->entries;i++)
		if(efi_guid_equals(&st->cfg_table[i].guid,guid))
			return st->cfg_table[i].table;
	EPRET(ENOENT);
}
