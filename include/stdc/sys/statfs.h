/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * asm-generic statfs ABI.  The 32-bit build uses the statfs64 layout carried
 * by generic syscall numbers 43 and 44, so block and file counts do not wrap.
 */

#ifndef _SYS_STATFS_H
#define _SYS_STATFS_H
#include<defines.h>
#include<stdint.h>

typedef struct{
	int32_t __val[2];
}fsid_t;

#if WORD_SIZE==4
typedef uint32_t statfs_word_t;
typedef uint64_t statfs_count_t;
#define STATFS_LAYOUT __attribute__((packed,aligned(4)))
#elif WORD_SIZE==8
typedef int64_t statfs_word_t;
typedef uint64_t statfs_count_t;
#define STATFS_LAYOUT
#else
#error word size unknown
#endif

struct statfs{
	statfs_word_t f_type;
	statfs_word_t f_bsize;
	statfs_count_t f_blocks;
	statfs_count_t f_bfree;
	statfs_count_t f_bavail;
	statfs_count_t f_files;
	statfs_count_t f_ffree;
	fsid_t f_fsid;
	statfs_word_t f_namelen;
	statfs_word_t f_frsize;
	statfs_word_t f_flags;
	statfs_word_t f_spare[4];
}STATFS_LAYOUT;

#if WORD_SIZE==4
static_assert(sizeof(struct statfs)==84,"ARM statfs64 ABI size mismatch");
#else
static_assert(sizeof(struct statfs)==120,"AArch64 statfs ABI size mismatch");
#endif

#define ST_RDONLY      0x0001
#define ST_NOSUID      0x0002
#define ST_NODEV       0x0004
#define ST_NOEXEC      0x0008
#define ST_SYNCHRONOUS 0x0010
#define ST_VALID       0x0020
#define ST_MANDLOCK    0x0040
#define ST_WRITE       0x0080
#define ST_APPEND      0x0100
#define ST_IMMUTABLE   0x0200
#define ST_NOATIME     0x0400
#define ST_NODIRATIME  0x0800
#define ST_RELATIME    0x1000
#define ST_NOSYMFOLLOW 0x2000
/* The filesystem is a disposable kernel-owned RAM media copy. */
#define ST_VOLATILE    0x4000

#ifdef USER
extern int statfs(const char*path,struct statfs*buf);
extern int fstatfs(int fd,struct statfs*buf);
#endif

#undef STATFS_LAYOUT
#endif
