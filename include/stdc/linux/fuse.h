/* SPDX-License-Identifier: ((GPL-2.0 WITH Linux-syscall-note) OR BSD-2-Clause) */

#ifndef _LINUX_FUSE_H
#define _LINUX_FUSE_H

#include<stddef.h>
#include<stdint.h>

#define FUSE_KERNEL_VERSION 7U
#define FUSE_KERNEL_MINOR_VERSION 31U
#define FUSE_ROOT_ID 1U

#define FUSE_ASYNC_READ (1U<<0)
#define FUSE_BIG_WRITES (1U<<5)
#define FUSE_MAX_PAGES (1U<<22)

enum fuse_opcode{
	FUSE_LOOKUP=1,
	FUSE_FORGET=2,
	FUSE_GETATTR=3,
	FUSE_READLINK=5,
	FUSE_OPEN=14,
	FUSE_READ=15,
	FUSE_WRITE=16,
	FUSE_STATFS=17,
	FUSE_RELEASE=18,
	FUSE_INIT=26,
	FUSE_OPENDIR=27,
	FUSE_READDIR=28,
	FUSE_RELEASEDIR=29,
	FUSE_DESTROY=38,
};

typedef struct fuse_attr{
	uint64_t ino;
	uint64_t size;
	uint64_t blocks;
	uint64_t atime;
	uint64_t mtime;
	uint64_t ctime;
	uint32_t atimensec;
	uint32_t mtimensec;
	uint32_t ctimensec;
	uint32_t mode;
	uint32_t nlink;
	uint32_t uid;
	uint32_t gid;
	uint32_t rdev;
	uint32_t blksize;
	uint32_t flags;
}fuse_attr;

typedef struct fuse_kstatfs{
	uint64_t blocks;
	uint64_t bfree;
	uint64_t bavail;
	uint64_t files;
	uint64_t ffree;
	uint32_t bsize;
	uint32_t namelen;
	uint32_t frsize;
	uint32_t padding;
	uint32_t spare[6];
}fuse_kstatfs;

typedef struct fuse_entry_out{
	uint64_t nodeid;
	uint64_t generation;
	uint64_t entry_valid;
	uint64_t attr_valid;
	uint32_t entry_valid_nsec;
	uint32_t attr_valid_nsec;
	fuse_attr attr;
}fuse_entry_out;

typedef struct fuse_attr_out{
	uint64_t attr_valid;
	uint32_t attr_valid_nsec;
	uint32_t dummy;
	fuse_attr attr;
}fuse_attr_out;

typedef struct fuse_forget_in{
	uint64_t nlookup;
}fuse_forget_in;

typedef struct fuse_getattr_in{
	uint32_t getattr_flags;
	uint32_t dummy;
	uint64_t fh;
}fuse_getattr_in;

typedef struct fuse_open_in{
	uint32_t flags;
	uint32_t open_flags;
}fuse_open_in;

typedef struct fuse_open_out{
	uint64_t fh;
	uint32_t open_flags;
	int32_t backing_id;
}fuse_open_out;

typedef struct fuse_release_in{
	uint64_t fh;
	uint32_t flags;
	uint32_t release_flags;
	uint64_t lock_owner;
}fuse_release_in;

typedef struct fuse_read_in{
	uint64_t fh;
	uint64_t offset;
	uint32_t size;
	uint32_t read_flags;
	uint64_t lock_owner;
	uint32_t flags;
	uint32_t padding;
}fuse_read_in;

typedef struct fuse_write_in{
	uint64_t fh;
	uint64_t offset;
	uint32_t size;
	uint32_t write_flags;
	uint64_t lock_owner;
	uint32_t flags;
	uint32_t padding;
}fuse_write_in;

typedef struct fuse_write_out{
	uint32_t size;
	uint32_t padding;
}fuse_write_out;

typedef struct fuse_statfs_out{
	fuse_kstatfs st;
}fuse_statfs_out;

typedef struct fuse_init_in{
	uint32_t major;
	uint32_t minor;
	uint32_t max_readahead;
	uint32_t flags;
	uint32_t flags2;
	uint32_t unused[11];
}fuse_init_in;

typedef struct fuse_init_out{
	uint32_t major;
	uint32_t minor;
	uint32_t max_readahead;
	uint32_t flags;
	uint16_t max_background;
	uint16_t congestion_threshold;
	uint32_t max_write;
	uint32_t time_gran;
	uint16_t max_pages;
	uint16_t map_alignment;
	uint32_t flags2;
	uint32_t max_stack_depth;
	uint16_t request_timeout;
	uint16_t unused[11];
}fuse_init_out;

typedef struct fuse_in_header{
	uint32_t len;
	uint32_t opcode;
	uint64_t unique;
	uint64_t nodeid;
	uint32_t uid;
	uint32_t gid;
	uint32_t pid;
	uint16_t total_extlen;
	uint16_t padding;
}fuse_in_header;

typedef struct fuse_out_header{
	uint32_t len;
	int32_t error;
	uint64_t unique;
}fuse_out_header;

typedef struct fuse_dirent{
	uint64_t ino;
	uint64_t off;
	uint32_t namelen;
	uint32_t type;
	char name[];
}fuse_dirent;

#define FUSE_REC_ALIGN(_x) (((_x)+sizeof(uint64_t)-1U)&~(sizeof(uint64_t)-1U))
#define FUSE_NAME_OFFSET offsetof(fuse_dirent,name)
#define FUSE_DIRENT_SIZE(_d) FUSE_REC_ALIGN(FUSE_NAME_OFFSET+(_d)->namelen)

static_assert(sizeof(fuse_attr)==88,"FUSE attribute ABI size mismatch");
static_assert(sizeof(fuse_kstatfs)==80,"FUSE statfs ABI size mismatch");
static_assert(sizeof(fuse_entry_out)==128,"FUSE entry ABI size mismatch");
static_assert(sizeof(fuse_attr_out)==104,"FUSE getattr ABI size mismatch");
static_assert(sizeof(fuse_open_out)==16,"FUSE open ABI size mismatch");
static_assert(sizeof(fuse_read_in)==40,"FUSE read ABI size mismatch");
static_assert(sizeof(fuse_write_in)==40,"FUSE write ABI size mismatch");
static_assert(sizeof(fuse_init_in)==64,"FUSE init input ABI size mismatch");
static_assert(sizeof(fuse_init_out)==64,"FUSE init output ABI size mismatch");
static_assert(sizeof(fuse_in_header)==40,"FUSE input header ABI size mismatch");
static_assert(sizeof(fuse_out_header)==16,"FUSE output header ABI size mismatch");
static_assert(FUSE_NAME_OFFSET==24,"FUSE dirent ABI size mismatch");

#endif
