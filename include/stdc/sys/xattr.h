/*
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Extended attributes, as Linux has them. The only ones there are a
 * file's access control lists, system.posix_acl_access and, on a folder,
 * system.posix_acl_default, see <linux/posix_acl_xattr.h>; asking for any
 * other name fails with ENOTSUP, or ENODATA when reading it.
 */

#ifndef _SYS_XATTR_H
#define _SYS_XATTR_H
#include<stddef.h>
#include<sys/types.h>

// setxattr: fail with EEXIST when it is there, or ENODATA when it is not
#define XATTR_CREATE  0x1
#define XATTR_REPLACE 0x2

// the longest name and value there may be
#define XATTR_NAME_MAX 255
#define XATTR_SIZE_MAX 65536

#ifdef USER
extern int setxattr(const char*path,const char*name,const void*value,size_t size,int flags);
extern int lsetxattr(const char*path,const char*name,const void*value,size_t size,int flags);
extern int fsetxattr(int fd,const char*name,const void*value,size_t size,int flags);
extern ssize_t getxattr(const char*path,const char*name,void*value,size_t size);
extern ssize_t lgetxattr(const char*path,const char*name,void*value,size_t size);
extern ssize_t fgetxattr(int fd,const char*name,void*value,size_t size);
extern ssize_t listxattr(const char*path,char*list,size_t size);
extern ssize_t llistxattr(const char*path,char*list,size_t size);
extern ssize_t flistxattr(int fd,char*list,size_t size);
extern int removexattr(const char*path,const char*name);
extern int lremovexattr(const char*path,const char*name);
extern int fremovexattr(int fd,const char*name);
#endif

#endif
