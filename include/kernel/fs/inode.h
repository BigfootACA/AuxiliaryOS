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
	/* a removed folder: it takes no new entries, and ilookup no longer finds it */
	bool dead;
};

/* Raw inode references require the caller to keep i_sb referenced. */
extern struct inode*ilookup(filesystem*sb,uint64_t ino);
extern struct inode*igrab(struct inode*node);
extern void iput(struct inode*node);
extern int file_attach_inode(file*fo);
extern uint64_t file_inode_number(const file*fo);
extern bool file_same_inode(const file*left,const file*right);
/*
 * Removing a folder: the first before anything removes it, giving up if it fails, so that the second, with the
 * filesystem's namespace_lock held once it is gone, cannot. Neither does anything to other files.
 */
extern int file_dir_removing(file*dir);
extern void file_dir_removed(file*dir);
#endif
