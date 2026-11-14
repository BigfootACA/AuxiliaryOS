#ifndef KERNEL_FS_DISK_ACL_H
#define KERNEL_FS_DISK_ACL_H

#include<stddef.h>

struct perm_acl;

extern int fs_disk_acl_parse(const void*data,size_t size,struct perm_acl**out);

#endif
