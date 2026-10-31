/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux compatible file modes and stat layout
 *
 */

#ifndef _SYS_STAT_H
#define _SYS_STAT_H
#include<stdint.h>
#include<time.h>

#define S_IFMT   0170000
#define S_IFSOCK 0140000
#define S_IFLNK  0120000
#define S_IFREG  0100000
#define S_IFBLK  0060000
#define S_IFDIR  0040000
#define S_IFCHR  0020000
#define S_IFIFO  0010000

#define S_ISLNK(m)  (((m)&S_IFMT)==S_IFLNK)
#define S_ISREG(m)  (((m)&S_IFMT)==S_IFREG)
#define S_ISDIR(m)  (((m)&S_IFMT)==S_IFDIR)
#define S_ISCHR(m)  (((m)&S_IFMT)==S_IFCHR)
#define S_ISBLK(m)  (((m)&S_IFMT)==S_IFBLK)
#define S_ISFIFO(m) (((m)&S_IFMT)==S_IFIFO)
#define S_ISSOCK(m) (((m)&S_IFMT)==S_IFSOCK)

/* Linux's 64-bit device-number encoding. */
#define major(dev) ((unsigned)(((dev)>>8)&0xfff)|((unsigned)((dev)>>32)&~0xfff))
#define minor(dev) ((unsigned)((dev)&0xff)|((unsigned)((dev)>>12)&~0xff))
#define makedev(ma,mi) ((dev_t)( \
	(((dev_t)(ma)&0xfff)<<8)|((dev_t)(mi)&0xff)| \
	(((dev_t)(ma)&~0xfff)<<32)|(((dev_t)(mi)&~0xff)<<12) \
))

struct stat{
	uint64_t st_dev;
	uint64_t st_ino;
#if defined(__x86_64__)
	uint64_t st_nlink;
	uint32_t st_mode;
	uint32_t st_uid;
	uint32_t st_gid;
	uint32_t __pad0;
	uint64_t st_rdev;
	int64_t st_size;
	int64_t st_blksize;
#else
	uint32_t st_mode;
	uint32_t st_nlink;
	uint32_t st_uid;
	uint32_t st_gid;
	uint64_t st_rdev;
	uint64_t __pad1;
	int64_t st_size;
	int32_t st_blksize;
	int32_t __pad2;
#endif
	int64_t st_blocks;
	union{struct{int64_t st_atime;uint64_t st_atime_nsec;};struct timespec st_atim;};
	union{struct{int64_t st_mtime;uint64_t st_mtime_nsec;};struct timespec st_mtim;};
	union{struct{int64_t st_ctime;uint64_t st_ctime_nsec;};struct timespec st_ctim;};
#if defined(__x86_64__)
	int64_t __unused[3];
#else
	uint32_t __unused4;
	uint32_t __unused5;
#endif
};

#if defined(__x86_64__)
static_assert(sizeof(struct stat)==144,"x86_64 stat ABI size mismatch");
#else
static_assert(sizeof(struct stat)==128,"aarch64 stat ABI size mismatch");
#endif

#ifdef USER
extern int stat(const char*path,struct stat*st);
extern int lstat(const char*path,struct stat*st);
extern int fstat(int fd,struct stat*st);
extern int fstatat(int dirfd,const char*path,struct stat*st,int flags);
extern int mkdir(const char*path,mode_t mode);
extern int mknodat(int dirfd,const char*path,mode_t mode,dev_t dev);
extern int mknod(const char*path,mode_t mode,dev_t dev);
extern int chmod(const char*path,mode_t mode);
extern int fchmod(int fd,mode_t mode);
extern int fchmodat(int dirfd,const char*path,mode_t mode,int flags);
extern mode_t umask(mode_t mask);
#endif

#endif
