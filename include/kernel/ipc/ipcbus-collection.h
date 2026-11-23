/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_IPC_IPCBUS_COLLECTION_H
#define _KERNEL_IPC_IPCBUS_COLLECTION_H
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/task/sync.h>
#include<kernel/ipc/ipcbus.h>

struct ipcbus_collection_entry{
	struct ipcbus_collection_entry*next;
	char path[256];
	uint32_t instance;
};

typedef struct ipcbus_collection{
	char path[256];
	mutex lock;
	struct ipcbus_collection_entry*entries;
	uint64_t generation;
	ipcbus_kproperty*count;
	ipcbus_kproperty*generation_prop;
	ipcbus_kmethod*list_page;
	ipcbus_kchannel*changed;
	int(*access_check)(const ipcbus_kread*read);
	bool ready;
}ipcbus_collection;

extern int ipcbus_collection_init(ipcbus_collection*c,const char*path);
extern int ipcbus_collection_init_modes(ipcbus_collection*c,const char*path,
	uint32_t read_mode,uint32_t method_mode);
extern int ipcbus_collection_init_checked(ipcbus_collection*c,const char*path,
	uint32_t read_mode,uint32_t method_mode,int(*check)(const ipcbus_kread*read));
extern int ipcbus_collection_init_system(ipcbus_collection*c,const char*path);
extern int ipcbus_collection_add(ipcbus_collection*c,const char*path,
	uint32_t instance);
extern void ipcbus_collection_remove(ipcbus_collection*c,const char*path);
extern void ipcbus_collection_changed(ipcbus_collection*c,const char*name);
/* A member's discovery metadata changed without a change in membership. */
extern void ipcbus_collection_invalidate(ipcbus_collection*c);
extern void ipcbus_collection_destroy(ipcbus_collection*c);
#endif
