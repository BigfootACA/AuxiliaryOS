/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_FS_INODE_H
#define KERNEL_FS_INODE_H
#include<kernel/fs/filesystem.h>

struct inode{
	/* A file or the filesystem's dcache keeps the superblock alive. */
	filesystem*i_sb;
	uint64_t i_ino;
	unsigned i_count;
	void*i_private;
	struct inode*hash_next;
	struct inode*reap_next;
	unsigned deferred_puts;
};

extern struct inode*ilookup(filesystem*sb,uint64_t ino);
extern struct inode*igrab(struct inode*node);
extern void iput(struct inode*node);
/* Consumes one inode reference and one reference to its superblock. */
extern void iput_deferred(struct inode*node);
extern int file_attach_inode(file*fo);
#endif
