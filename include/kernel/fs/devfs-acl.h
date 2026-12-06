/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Device-node permissions shared with IPCBUS objects. */
#ifndef _KERNEL_FS_DEVFS_ACL_H
#define _KERNEL_FS_DEVFS_ACL_H
#include<stdbool.h>
#include<stdint.h>

struct file;
struct perm_cred;
typedef struct devfs_acl devfs_acl;

extern devfs_acl*devfs_acl_find(const char*name);
extern devfs_acl*devfs_acl_get(devfs_acl*acl);
extern void devfs_acl_put(devfs_acl*acl);
extern int devfs_acl_attach(devfs_acl*acl,struct file*node);
extern struct file*devfs_acl_node_ref(devfs_acl*acl);
extern void devfs_acl_retire(devfs_acl*acl);
extern bool devfs_acl_allows(devfs_acl*acl,const struct perm_cred*cred,uint32_t want);

#endif
