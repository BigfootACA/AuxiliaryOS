/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Character/block device registry and devtmpfs
 *
 */

#ifndef _KERNEL_DEVTMPFS_H
#define _KERNEL_DEVTMPFS_H

#if defined(HAVE_size_t)
extern size_t devfs_uevent_trigger(void);
#endif

#if defined(HAVE_file_operations)&&defined(HAVE_file_type)&&defined(HAVE_mode_t)&&defined(HAVE_dev_t)
extern int devfs_register(
	const char*name,file_type type,dev_t rdev,mode_t mode,
	const file_operations*ops,void*data
);
extern int devfs_register_owned(
	const char*name,file_type type,dev_t rdev,mode_t mode,
	const file_operations*ops,void*data,uid_t uid,gid_t gid
);
extern int devfs_unregister(const char*name,file_type type,dev_t rdev);
extern int devfs_mkdir(const char*name);
extern int devfs_symlink(const char*name,const char*target);
/* Remove only if the named link still has this exact target. */
extern int devfs_unlink(const char*name,const char*target);
extern int devfs_readlink(const char*name,char*target,size_t size,size_t*used);
extern int devfs_bind(file*fo);
extern int devtmpfs_init(void);
extern int memdev_init(void);
#endif

#endif
