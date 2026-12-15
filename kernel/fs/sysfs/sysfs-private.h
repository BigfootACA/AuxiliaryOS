/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_FS_SYSFS_PRIVATE_H
#define KERNEL_FS_SYSFS_PRIVATE_H

#include<stdbool.h>
#include<kernel/fs/sysfs.h>
#include<kernel/fs/filesystem.h>

typedef struct sysfs_attribute_entry sysfs_attribute_entry;
typedef void (*sysfs_attribute_publish_test_hook)(const char*path,void*);
typedef void (*sysfs_attribute_unregister_test_hook)(const char*path,void*);
typedef void (*sysfs_attribute_hold_test_hook)(void*);

extern int sysfs_attribute_publish(const sysfs_attribute*attribute);
extern void sysfs_attribute_set_publish_test_hook(sysfs_attribute_publish_test_hook hook,void*context);
extern void sysfs_attribute_set_unregister_test_hook(sysfs_attribute_unregister_test_hook hook,void*context);
extern void sysfs_attribute_set_hold_test_hook(sysfs_attribute_hold_test_hook hook,void*context);
extern int sysfs_attribute_acquire(const char*path,sysfs_attribute_entry**out);
extern void sysfs_attribute_release(sysfs_attribute_entry*entry);
extern int sysfs_attribute_hold(sysfs_attribute_entry*entry,const sysfs_attribute**attribute);
extern void sysfs_attribute_drop(sysfs_attribute_entry*entry);
extern int sysfs_attribute_child(const char*parent,size_t index,char*name,size_t size,file_dirent_info*info);
extern bool sysfs_attribute_directory(const char *path);
extern size_t sysfs_attribute_count(void);

#endif
