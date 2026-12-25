/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FS_TMPFS_TMPFS_TMPFS_PRIVATE_H
#define KERNEL_FS_TMPFS_TMPFS_TMPFS_PRIVATE_H

#define TAG "tmpfs"
#include<assert.h>
#include<errno.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<list.h>
#include<hashmap.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/xarray.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/mm/page.h>
#include<kernel/mm/swap.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/tmpfs.h>
#include<kernel/fs/metadata.h>
#include<kernel/time/timer.h>
#include<kernel/task/perm.h>
#include<kernel/task/cgroup.h>
#include<kernel/mm/filemap.h>

#define TMPFS_HASH_MIN 8
// a position is one past an offset and has to fit a 32-bit off_t
#define TMPFS_OFFSET_MAX (INT32_MAX-1)

typedef struct tmpfs_node tmpfs_node;
typedef struct tmpfs_dirent tmpfs_dirent;
typedef struct tmpfs_super tmpfs_super;
typedef struct tmpfs_xattr tmpfs_xattr;

struct tmpfs_xattr{
	tmpfs_xattr*next;
	size_t size;
	char*name;
	void*value;
};

// a name in a directory, which owns one reference on the node it stands for
struct tmpfs_dirent{
	list node;
	list hnode;
	tmpfs_node*inode;
	// where this entry sits in its directory, kept until it leaves that name
	uint32_t offset;
	char name[FILE_NAME_MAX];
};

struct tmpfs_node{
	void *security;
	// a directory has one name at most, so only it knows its parent
	tmpfs_node*parent;
	tmpfs_super*super;
	// under the superblock lock: entries for this node, and directories in it
	unsigned names;
	unsigned subdirs;
	// counts against the node limit until it is freed
	bool charged;
	file_type type;
	mode_t mode;
	// under the superblock lock, with mode: its owner and access and default lists
	uid_t uid;
	gid_t gid;
	perm_acl*acl;
	perm_acl*dflt;
	tmpfs_xattr*xattrs;
	size_t xattr_bytes;
	dev_t rdev;
	uint64_t ino;
	spinlock refs_lock;
	int refcnt;
	unsigned cache_refs;
	unsigned charge_refs;
	unsigned active_refs;
	bool cache_releasing;
	bool charge_releasing;
	uint64_t size;
	page**pages;
	char*target;
	size_t page_slots;
	list*children;
	size_t child_count;
	hashmap by_name;
	uint32_t next_offset;
	bool offset_wrapped;
	bool indexed;
	struct xarray offsets;
	file_times times;
	int64_t birth;
	uint64_t birth_nsec;
	file_attribute attributes;
	struct address_space mapping;
};

struct tmpfs_super{
	unsigned refs;
	tmpfs_node*root;
	spinlock lock;
	uint64_t next_ino;
	size_t nodes;
	size_t nodes_limit;
	size_t bytes;
	size_t size_limit;
	char label[FILE_NAME_MAX];
};

/*
 * Stamp a node. TMPFS_TIME_MODIFY implies a change to the file's contents, so
 * it always carries a metadata change with it, the way POSIX describes mtime
 * and ctime moving together on a write.
 */
typedef enum tmpfs_time_kind{
	TMPFS_TIME_ACCESS=1,
	TMPFS_TIME_MODIFY=2,
	TMPFS_TIME_CHANGE=4,
	TMPFS_TIME_ALL=7,
}tmpfs_time_kind;

extern void tmpfs_node_touch(tmpfs_node*n,tmpfs_time_kind kind);
extern tmpfs_node*tmpfs_node_ref(tmpfs_node*n);
extern void tmpfs_node_unref(tmpfs_node*n);
extern void*tmpfs_inode_get(file*fo);
extern void tmpfs_inode_put(void*data);
extern void tmpfs_node_cache_ref(void*data);
extern void tmpfs_node_cache_unref(void*data);
extern void tmpfs_super_ref(tmpfs_super*sb);
extern void tmpfs_super_unref(tmpfs_super*sb);
extern int tmpfs_open_inode(file*parent,file**out,const char*name,struct inode*node,file_flag flags);
extern tmpfs_dirent*tmpfs_dirent_new(const char*name,tmpfs_node*n);
extern void tmpfs_name_get(tmpfs_node*dir,tmpfs_node*n);
extern void tmpfs_name_put(tmpfs_node*dir,tmpfs_node*n);
extern void tmpfs_dir_add(tmpfs_node*dir,tmpfs_dirent*entry);
extern void tmpfs_dir_add_at(tmpfs_node*dir,tmpfs_dirent*entry,uint32_t offset);
extern void tmpfs_dir_del(tmpfs_node*dir,tmpfs_dirent*entry);
extern void tmpfs_name_uncharge(tmpfs_super*sb,tmpfs_node*n);
extern tmpfs_dirent*tmpfs_dir_next(tmpfs_node*dir,size_t position);
extern tmpfs_dirent*tmpfs_dir_lookup(tmpfs_node*dir,const char*name);
extern page*tmpfs_node_page(tmpfs_node*n,size_t off,bool create);
/* Whether reclaim has put away the page holding byte off. sb->lock is held. */
extern bool tmpfs_node_page_away(tmpfs_node*n,size_t off);
extern bool tmpfs_node_drop_page(page*p,bool from_cache);
extern void tmpfs_node_truncate(tmpfs_super*sb,tmpfs_node*n,uint64_t size);
extern tmpfs_super*tmpfs_file_super(file*fo);
extern tmpfs_node*tmpfs_file_node(file*fo);
extern int tmpfs_mount(filesystem*fs,file*root);
extern int tmpfs_umount(filesystem*fs);
extern int tmpfs_open(file*parent,file**out,const char*name,file_flag flag);
extern int tmpfs_create(file*parent,file**out,const char*name,file_flag flag,mode_t mode);
extern int tmpfs_mknod(file*parent,file**out,const char*name,file_type type,mode_t mode,dev_t rdev);
extern int tmpfs_symlink(file*parent,file**out,const char*name,const char*target);
extern int tmpfs_readlink(file*fo,char*target,size_t len,size_t*used);
extern int tmpfs_get_metadata(file*fo,file_metadata*metadata);
extern int tmpfs_set_metadata(file*fo,const file_metadata*metadata);
extern int tmpfs_get_perm(file*fo,file_perm*perm);
extern void *tmpfs_get_security(file *fo);
extern int tmpfs_set_security(file *fo, void *blob);
extern int tmpfs_set_perm(file*fo,unsigned what,const file_perm*perm);
extern int tmpfs_get_default_acl(file*fo,perm_acl**acl);
extern int tmpfs_set_default_acl(file*fo,perm_acl*acl);
extern int tmpfs_getxattr(file*fo,const char*name,void*value,size_t size,size_t*len);
extern int tmpfs_setxattr(file*fo,const char*name,const void*value,size_t size,int flags);
extern int tmpfs_listxattr(file*fo,char*list,size_t size,size_t*len);
extern int tmpfs_removexattr(file*fo,const char*name);
extern const struct address_space_operations tmpfs_filemap_aops;
extern int tmpfs_get_label(filesystem*fs,char*label,size_t capacity);
extern int tmpfs_set_label(filesystem*fs,const char*label);

extern tmpfs_node*tmpfs_node_new(file_type type,mode_t mode,uint64_t ino);

#endif
