/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bootmenu-private.h"
#include<stdio.h>
#include<string.h>

/*
 * UEFI Standard Boot: a filesystem holding the removable-media file for this
 * architecture boots from it, as firmware enumerates such volumes itself.
 */
static int bootmenu_uefi_scan(const bootmenu_volume*volumes,size_t count,bootmenu_list*list){
	for(size_t index=0;index<count;index++){
		const bootmenu_volume*volume=&volumes[index];
		bootmenu_entry*entry;
		if(!bootmenu_volume_has_file(volume,BOOTMENU_EFI_DEFAULT))continue;
		if(!(entry=bootmenu_list_add(list)))return -1;
		entry->backend=bootmenu_backend_uefi.name;
		entry->action=BOOTMENU_ACTION_EFI;
		snprintf(entry->id,sizeof(entry->id),"uefi:%s",volume->device);
		snprintf(
			entry->title,sizeof(entry->title),"UEFI OS (%s)",
			volume->label[0]?volume->label:volume->device
		);
		snprintf(entry->detail,sizeof(entry->detail),"%s %s",volume->device,BOOTMENU_EFI_DEFAULT);
		if(bootmenu_volume_path(volume,BOOTMENU_EFI_DEFAULT,entry->path,sizeof(entry->path))<0){
			list->count--;
			return -1;
		}
	}
	return 0;
}

const bootmenu_backend bootmenu_backend_uefi={
	.name="UEFI",
	.scan=bootmenu_uefi_scan,
};
