#include "../../bootmenu/boot-item-list.h"
#include <errno.h>
#include <string.h>

void confd_test_boot_item_list(int bus,void(*check)(bool,const char*)){
	static boot_item folder,folder2,child;
	boot_item_list list={0};
	memset(&folder,0,sizeof(folder));
	memset(&folder2,0,sizeof(folder2));
	memset(&child,0,sizeof(child));
	strcpy(folder.id,"list-folder");
	strcpy(folder.name,"Folder");
	folder.mode=BOOT_ITEM_FOLDER;
	folder.persist=true;
	strcpy(child.id,"list-child");
	strcpy(child.name,"Linux");
	strcpy(child.parent,folder.id);
	child.mode=BOOT_ITEM_LINUX;
	child.persist=true;
	strcpy(child.extra.linux_data.kernel,"/boot/Image");
	check(boot_item_save(bus,&folder)==0&&boot_item_save(bus,&child)==0&&
		boot_item_list_load(bus,&list)==0&&list.count==2,
		"boot item list loads a folder and its child");
	check(boot_item_list_validate_delete(&list,folder.id)<0&&errno==EBUSY&&
		boot_item_list_validate_delete(&list,child.id)==0,
		"a folder with children cannot be deleted");
	folder.persist=false;
	check(boot_item_list_validate_update(&list,&folder)<0&&errno==EINVAL,
		"a persisted child cannot lose its persisted parent");
	check(boot_item_save(bus,&folder)==0&&boot_item_list_load(bus,&list)<0&&
		errno==EINVAL&&list.count==2,
		"a persisted child of a transient folder is rejected on load");
	folder.persist=true;
	check(boot_item_save(bus,&folder)==0,"restore the persisted folder");
	strcpy(child.parent,"missing");
	check(boot_item_list_validate_update(&list,&child)<0&&errno==ENOENT,
		"an edit referring to a missing parent is rejected before saving");
	check(boot_item_save(bus,&child)==0&&boot_item_list_load(bus,&list)<0&&
		errno==ENOENT&&list.count==2,
		"missing parent is rejected without replacing the previous list");
	strcpy(folder2.id,"list-folder2");
	strcpy(folder2.name,"Other");
	folder2.persist=true;
	folder2.mode=BOOT_ITEM_UEFI_OPTION;
	strcpy(child.parent,folder2.id);
	check(boot_item_save(bus,&folder2)==0&&boot_item_save(bus,&child)==0&&
		boot_item_list_load(bus,&list)<0&&errno==EINVAL&&list.count==2,
		"a non-folder parent is rejected without replacing the previous list");
	folder2.mode=BOOT_ITEM_FOLDER;
	strcpy(folder2.parent,folder.id);
	strcpy(folder.parent,folder2.id);
	strcpy(child.parent,folder.id);
	check(boot_item_save(bus,&folder2)==0&&boot_item_save(bus,&folder)==0&&
		boot_item_save(bus,&child)==0&&boot_item_list_load(bus,&list)<0&&
		errno==ELOOP&&list.count==2,
		"folder cycles are rejected without replacing the previous list");
	boot_item_list_clear(&list);
	check(boot_item_delete(bus,child.id)==0&&boot_item_delete(bus,folder.id)==0&&
		boot_item_delete(bus,folder2.id)==0,"boot item list fixtures are removed");
}
