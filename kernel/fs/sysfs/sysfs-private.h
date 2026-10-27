/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_FS_SYSFS_PRIVATE_H
#define KERNEL_FS_SYSFS_PRIVATE_H

#include<stdbool.h>
#include<kernel/fs/sysfs.h>

typedef struct sysfs_attribute_entry sysfs_attribute_entry;

extern int sysfs_attribute_publish(const sysfs_attribute*attribute);
extern int sysfs_attribute_acquire(const char*path,sysfs_attribute_entry**out);
extern void sysfs_attribute_release(sysfs_attribute_entry*entry);
extern int sysfs_attribute_hold(sysfs_attribute_entry*entry,const sysfs_attribute**attribute);
extern void sysfs_attribute_drop(sysfs_attribute_entry*entry);
extern const sysfs_attribute*sysfs_attribute_value(const sysfs_attribute_entry*entry);
extern int sysfs_attribute_child(const char*parent,size_t index,char*name,size_t size);
extern bool sysfs_attribute_directory(const char *path);
extern size_t sysfs_attribute_count(void);

#endif
