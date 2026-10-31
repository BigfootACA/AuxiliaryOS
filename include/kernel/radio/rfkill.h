/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_RFKILL_H
#define _KERNEL_RFKILL_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>

typedef struct device device;
typedef struct rfkill rfkill;
typedef struct rfkill_info rfkill_info;
typedef struct rfkill_ops rfkill_ops;
typedef enum rfkill_type rfkill_type;

#define RFKILL_IPCBUS_PATH_MAX 160U

enum rfkill_type{
	RFKILL_TYPE_ALL=0,
	RFKILL_TYPE_WLAN,
	RFKILL_TYPE_BLUETOOTH,
	RFKILL_TYPE_UWB,
	RFKILL_TYPE_WIMAX,
	RFKILL_TYPE_WWAN,
	RFKILL_TYPE_GPS,
	RFKILL_TYPE_FM,
	RFKILL_TYPE_NFC,
	RFKILL_TYPE_MAX,
};

struct rfkill_ops{
	int(*set_block)(rfkill*rfk,bool blocked);
};

struct rfkill{
	const char*name;
	device*dev;
	rfkill_type type;
	const rfkill_ops*ops;
	void*private;
	mutex lock;
	unsigned id;
	unsigned sysfs_index;
	unsigned users;
	/* Published ipcbus object, owned by the rfkill core. */
	void*ipcbus;
	char ipcbus_path[RFKILL_IPCBUS_PATH_MAX];
	struct sysfs_attribute**sysfs_files;
	size_t sysfs_count;
	rfkill*next;
	bool blocked;
	bool hard_blocked;
	bool registered;
	bool registering;
	bool unregistering;
};

struct rfkill_info{
	unsigned id;
	const char*name;
	rfkill_type type;
	bool blocked;
	bool hard;
};

extern const char*rfkill_type_name(rfkill_type type);
extern rfkill_type rfkill_find_type(const char*name);
extern int rfkill_register(rfkill*rfk);
extern int rfkill_unregister(rfkill*rfk);
extern int rfkill_set_block(rfkill*rfk,bool blocked);
extern int rfkill_set_hard_blocked(rfkill*rfk,bool blocked);
extern int rfkill_get_blocked(rfkill*rfk,bool*blocked);
extern int rfkill_get_soft_blocked(rfkill*rfk,bool*blocked);
extern int rfkill_get_hard_blocked(rfkill*rfk,bool*blocked);
extern rfkill*rfkill_find_by_name(const char*name);
extern rfkill*rfkill_find_by_id(unsigned id);
extern size_t rfkill_snapshot(rfkill_info*items,size_t capacity);
extern int rfkill_put(rfkill*rfk);
extern int rfkill_sysfs_add(rfkill*rfk);
extern int rfkill_sysfs_remove(rfkill*rfk);
extern void rfkill_ipcbus_register(rfkill*rfk);
extern void rfkill_ipcbus_unregister(rfkill*rfk);
extern void rfkill_ipcbus_changed(rfkill*rfk);
extern int rfkill_ipcbus_path(rfkill*rfk,char*path,size_t size);

#endif
