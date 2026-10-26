/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUX_SYS_STATVFS_H
#define AUX_SYS_STATVFS_H
#include<sys/types.h>
#ifdef __cplusplus
extern "C"{
#endif
struct statvfs{
	unsigned long f_bsize,f_frsize;
	uint64_t f_blocks,f_bfree,f_bavail;
	uint64_t f_files,f_ffree,f_favail;
	unsigned long f_fsid,f_flag,f_namemax;
};
extern int statvfs(const char*path,struct statvfs*st);
extern int fstatvfs(int fd,struct statvfs*st);
#ifdef __cplusplus
}
#endif
#endif
