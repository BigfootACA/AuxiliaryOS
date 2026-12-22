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
/* The name of the registered node at this position, false past the last. */
extern bool devfs_node_name(size_t index,char*name,size_t size);
#endif

#if defined(HAVE_file_operations)&&defined(HAVE_file_type)&&defined(HAVE_mode_t)&&defined(HAVE_dev_t)
struct devfs_entry;
extern void*devfs_security_blob(const struct devfs_entry*entry);
extern const char*devfs_entry_name(const struct devfs_entry*entry);
extern dev_t devfs_entry_rdev(const struct devfs_entry*entry);
typedef struct devfs_unregister_item{
	const char*name;
	file_type type;
	dev_t rdev;
}devfs_unregister_item;
typedef struct devfs_register_item{
	const char*name;
	file_type type;
	dev_t rdev;
	mode_t mode;
	uid_t uid;
	gid_t gid;
	const file_operations*ops;
	void*data;
}devfs_register_item;
extern int devfs_register(
	const char*name,file_type type,dev_t rdev,mode_t mode,
	const file_operations*ops,void*data
);
extern int devfs_check_name(const char*name);
extern int devfs_register_owned(
	const char*name,file_type type,dev_t rdev,mode_t mode,
	const file_operations*ops,void*data,uid_t uid,gid_t gid
);
extern int devfs_unregister(const char*name,file_type type,dev_t rdev);
extern int devfs_reserve_unregister(const char*name,file_type type,dev_t rdev,void*owner);
extern int devfs_cancel_unregister(const char*name,file_type type,dev_t rdev,void*owner);
extern int devfs_unregister_reserved(const char*name,file_type type,dev_t rdev,void*owner);
extern int devfs_unregister_batch(const devfs_unregister_item*items,size_t count,void*owner);
extern int devfs_replace_batch(const devfs_unregister_item*items,size_t count,
	const devfs_register_item*adds,size_t added,void*owner,void(*publish)(void*));
extern int devfs_mkdir(const char*name);
extern int devfs_symlink(const char*name,const char*target);
/* Remove only if the named link still has this exact target. */
extern int devfs_unlink(const char*name,const char*target);
extern int devfs_readlink(const char*name,char*target,size_t size,size_t*used);
extern int devfs_bind(file*fo);
/*
 * What cred may do to the node registered for rdev, asked the way opening
 * that node would be: 0, or EACCES when it may not, ENXIO when no such node
 * is registered, ENODEV when the registry has no mount to look in.
 */
extern int devfs_permission(
	file_type type,dev_t rdev,const struct perm_cred*cred,uint32_t want
);
extern int devtmpfs_init(void);
extern int memdev_init(void);
#ifdef CONFIG_MM_SELFTEST
extern const file_operations*memdev_test_ops(void);
#endif
#endif

#endif
