/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KERNEL_FS_FUSE_INODE_PRIVATE_H
#define KERNEL_FS_FUSE_INODE_PRIVATE_H
#include"fuse-private.h"
#include<kernel/mm/filemap.h>
typedef struct fuse_mapping_file fuse_mapping_file;
struct fuse_mapping_file{
	uint64_t fh;
	uint32_t flags;
};
struct fuse_inode{
	fs_node_entry index;
	fuse_super*super;
	uint64_t nodeid,version,until;
	unsigned refs;
	fuse_attr attr;
	mutex change;
	mutex busy_lock;
	mutex mapping_lock;
	fuse_mapping_file*mapping_file;
	bool busy;
	struct address_space mapping;
};
extern fuse_inode*fuse_inode_get(fuse_super*super,uint64_t nodeid);
extern fuse_inode*fuse_inode_ref(fuse_inode*node);
extern void fuse_inode_put(fuse_inode*node);
extern uint64_t fuse_attr_version(fuse_super*super);
extern void fuse_inode_read(fuse_inode*node,fuse_attr*attr,uint64_t*until,bool*busy);
extern int fuse_inode_apply(fuse_inode*node,const fuse_attr*attr,uint64_t seconds,
	uint32_t nsec,uint64_t version,bool force,bool*applied);
extern void fuse_inode_invalidate(fuse_inode*node);
extern void fuse_inode_change(fuse_inode*node,bool begin);
extern void fuse_inode_publish_write(fuse_inode*node,uint64_t end);
extern void fuse_inode_sync_mapping(fuse_inode*node,bool locked);
extern int fuse_inode_mapping_read(fuse_inode*node,uint64_t offset,void*buffer,
	size_t length);
extern void fuse_inode_mapping_close(fuse_inode*node);
extern const struct address_space_operations fuse_filemap_aops;
#endif
