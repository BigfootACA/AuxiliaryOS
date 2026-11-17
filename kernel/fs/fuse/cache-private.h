/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KERNEL_FS_FUSE_CACHE_PRIVATE_H
#define KERNEL_FS_FUSE_CACHE_PRIVATE_H
#include"inode-private.h"
#include<kernel/fs/inode.h>

typedef struct fuse_lookup_ref{
	fuse_super*super;
	uint64_t nodeid;
	unsigned refs;
}fuse_lookup_ref;

typedef struct fuse_file{
	fuse_super*super;
	fuse_inode*node;
	fuse_lookup_ref*lookup;
	file*path;
	uint64_t nodeid;
	uint64_t fh;
	uint64_t dir_offset;
	size_t dir_index;
	size_t dir_pos;
	size_t dir_used;
	uint8_t*dir_buffer;
	uint32_t flags;
	bool root;
	bool created;
	bool opened;
	bool dir_plus;
}fuse_file;

extern fuse_lookup_ref*fuse_lookup_new(fuse_super*super,uint64_t nodeid);
extern void fuse_lookup_put(fuse_lookup_ref*ref);
extern int fuse_refresh(file*fo,fuse_attr*attr);
extern uint64_t fuse_inode_number(file*fo);
extern void*fuse_cache_get(file*fo);
extern void fuse_cache_put(void*data);
extern bool fuse_d_revalidate(file*parent,struct inode*node,uint64_t time);
extern int fuse_open_inode(file*parent,file**out,const char*name,struct inode*node,file_flag flags);
extern void fuse_cache_invalidate(fuse_super*super);
extern void fuse_cache_invalidate_inode(fuse_super*super,uint64_t nodeid,
	int64_t offset,int64_t length);
extern int fuse_cache_notify(fuse_super*super,const fuse_out_header*header,size_t size);
#endif
