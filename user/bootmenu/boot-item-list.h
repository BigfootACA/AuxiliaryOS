#ifndef AUXILIARYOS_USER_BOOT_ITEM_LIST_H
#define AUXILIARYOS_USER_BOOT_ITEM_LIST_H

#include "boot-item.h"

#define BOOT_ITEM_LIST_MAX 128U

typedef struct boot_item_list{
	boot_item*items;
	size_t count;
}boot_item_list;

extern void boot_item_list_clear(boot_item_list*list);
extern int boot_item_list_load(int bus,boot_item_list*list);
extern int boot_item_manage_list(int bus,boot_item_list*list);
extern int boot_item_list_decode(const ipcbus_value*value,boot_item_list*list);
extern int boot_item_list_validate(const boot_item_list*list);
extern int boot_item_list_validate_update(const boot_item_list*list,const boot_item*item);
extern int boot_item_list_validate_delete(const boot_item_list*list,const char*id);

#endif
