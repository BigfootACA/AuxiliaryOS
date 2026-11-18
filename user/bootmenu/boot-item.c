#include"boot-item.h"
#include<errno.h>
#include<string.h>

static bool item_id_valid(const char*id,bool empty){
	size_t length=strnlen(id,BOOT_ITEM_ID_MAX);
	if(!length)return empty;
	if(length>=BOOT_ITEM_ID_MAX||!strcmp(id,".")||!strcmp(id,".."))return false;
	for(size_t index=0;index<length;index++){
		char ch=id[index];
		if(!((ch>='a'&&ch<='z')||(ch>='A'&&ch<='Z')||
		     (ch>='0'&&ch<='9')||ch=='-'||ch=='_'||ch=='.'))return false;
	}
	return true;
}

int boot_item_validate(const boot_item*item){
	if(!item||!item_id_valid(item->id,false)||!item_id_valid(item->parent,true)||
	   !strcmp(item->id,item->parent)||!item->name[0]||
	   strnlen(item->name,sizeof(item->name))>=sizeof(item->name)||
	   strnlen(item->description,sizeof(item->description))>=sizeof(item->description)||
	   strnlen(item->icon,sizeof(item->icon))>=sizeof(item->icon))
		return -(errno=EINVAL);
	switch(item->mode){
	case BOOT_ITEM_FOLDER:
	case BOOT_ITEM_UEFI_OPTION:
		return 0;
	case BOOT_ITEM_EFI:
		if(!item->extra.efi.path[0]&&!item->extra.efi.firmware_volume_guid[0])
			return -(errno=EINVAL);
		return boot_config_efi_data_validate(&item->extra.efi);
	case BOOT_ITEM_LINUX:
		return boot_config_linux_data_validate(&item->extra.linux_data);
	default:
		return -(errno=EINVAL);
	}
}
