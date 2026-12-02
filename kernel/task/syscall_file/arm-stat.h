/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_TASK_SYSCALL_FILE_ARM_STAT_H
#define _KERNEL_TASK_SYSCALL_FILE_ARM_STAT_H

#include<stdint.h>
#include<stddef.h>
#include<assert.h>

/* Linux arch/arm struct stat64: 64-bit fields align to eight bytes. */
struct arm_stat64{
	uint64_t dev;
	uint32_t pad0,ino32,mode,nlink,uid,gid;
	uint64_t rdev;
	uint32_t pad1[2];
	int64_t size;
	uint32_t blksize,pad2;
	uint64_t blocks;
	uint32_t atime,atime_nsec,mtime,mtime_nsec,ctime,ctime_nsec;
	uint64_t ino;
};

static_assert(sizeof(struct arm_stat64)==104,"ARM stat64 ABI size mismatch");
static_assert(offsetof(struct arm_stat64,ino32)==12,"ARM stat64 ino32 offset mismatch");
static_assert(offsetof(struct arm_stat64,size)==48,"ARM stat64 size offset mismatch");
static_assert(offsetof(struct arm_stat64,ino)==96,"ARM stat64 ino offset mismatch");

#endif
