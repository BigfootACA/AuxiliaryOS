#include "../confd.h"
#include "../../bootmenu/boot-item.h"
#include <errno.h>
#include <string.h>
#include <unistd.h>

#define ITEM_STORE "/tmp/confd-boot-item-test.json"
#define ITEM_PATH "/boot/configs/confd-test"

void confd_test_boot_items(int bus,void(*check)(bool,const char*)){
	static boot_item item,loaded;
	confd_store disk={0};
	ipcbus_value*value=NULL;
	bool ok;
	memset(&item,0,sizeof(item));
	strcpy(item.id,"confd-test");
	strcpy(item.name,"Test Linux");
	item.enabled=true;
	item.shown=true;
	item.mode=BOOT_ITEM_LINUX;
	strcpy(item.extra.linux_data.kernel,"/boot/Image");
	strcpy(item.extra.linux_data.initrd[0],"/boot/first");
	strcpy(item.extra.linux_data.initrd[1],"/boot/second");
	item.extra.linux_data.initrd_count=2;
	item.extra.linux_data.memory.base=0x80000000;
	item.extra.linux_data.memory.size=0x1000;
	ok=boot_item_save(bus,&item)==0&&boot_item_load(bus,item.id,&loaded)==0&&
		loaded.extra.linux_data.initrd_count==2&&
		!strcmp(loaded.extra.linux_data.initrd[1],"/boot/second")&&
		loaded.extra.linux_data.memory.base==0x80000000;
	check(ok,"boot item store round trips Linux lists and memory through confd");
	check(ok&&conf_save(bus,BOOT_ITEM_NAMESPACE,ITEM_STORE,NULL)==0&&
		confd_load(&disk,ITEM_STORE,NULL,false,false)==0&&
		!(value=confd_get(&disk,ITEM_PATH,false))&&errno==ENOENT,
		"transient boot item is absent from saved configuration");
	ipcbus_value_free(value);value=NULL;confd_clear(&disk);
	item.persist=true;
	ok=boot_item_save(bus,&item)==0&&conf_save(bus,BOOT_ITEM_NAMESPACE,ITEM_STORE,NULL)==0&&
		confd_load(&disk,ITEM_STORE,NULL,false,false)==0&&
		(value=confd_get(&disk,ITEM_PATH,false))&&boot_item_decode(&loaded,value)==0&&
		loaded.persist&&loaded.extra.linux_data.initrd_count==2;
	check(ok,"persistent boot item survives a configuration save and reload");
	ipcbus_value_free(value);value=NULL;confd_clear(&disk);
	item.extra.linux_data.initrd_count=BOOT_CONFIG_PATH_COUNT_MAX+1;
	check(boot_item_save(bus,&item)<0&&errno==EINVAL&&
		boot_item_load(bus,item.id,&loaded)==0&&loaded.persist&&
		loaded.extra.linux_data.initrd_count==2,
		"invalid boot item leaves the saved item intact");
	check(boot_item_delete(bus,item.id)==0&&boot_item_load(bus,item.id,&loaded)<0&&
		errno==ENOENT,"boot item delete removes the item");
	unlink(ITEM_STORE);
}
