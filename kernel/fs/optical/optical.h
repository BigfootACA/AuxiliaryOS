/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FS_OPTICAL_OPTICAL_H
#define KERNEL_FS_OPTICAL_OPTICAL_H

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/core/initdata.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/metadata.h>
#include<kernel/mm/filemap.h>
#include<kernel/storage/block-registry.h>

typedef struct optical_super optical_super;
typedef struct optical_node optical_node;

#define OPTICAL_OVERFLOW_ID 65534U

typedef struct optical_extent{
	uint64_t offset;
	uint64_t length;
	bool hole;
}optical_extent;

typedef struct optical_entry{
	char name[FILE_NAME_MAX];
	uint64_t location;
	uint64_t ino;
	uint8_t type;
}optical_entry;

typedef struct optical_format{
	int(*probe)(optical_super*super);
	int(*next)(optical_node*directory,uint64_t*cursor,optical_entry*entry);
	int(*load)(optical_super*super,uint64_t location,optical_node**node);
	int(*load_entry)(optical_node*directory,uint64_t location,optical_node**node);
	bool(*name_equal)(optical_super*super,const char*left,const char*right);
	void(*destroy)(optical_super*super);
	bool case_insensitive;
}optical_format;

struct optical_super{
	gendisk*disk;
	uint64_t generation;
	const char*mount_options;
	uint64_t bytes;
	uint64_t blocks;
	uint64_t free_blocks;
	uint64_t free_files;
	uint32_t block_size;
	char label[FILE_NAME_MAX];
	const optical_format*format;
	bool exclusive;
	bool claim_held;
	/* F2FS keeps this after converting its write claim for unmount. */
	bool shared_range;
	void*private;
	void*write_context;
	optical_node*root;
};

struct optical_node{
	optical_super*super;
	unsigned refs;
	uint64_t location;
	uint64_t size;
	uint64_t allocated;
	uint64_t ino;
	unsigned depth;
	mode_t mode;
	dev_t rdev;
	uid_t uid;
	gid_t gid;
	bool owner_valid;
	struct perm_acl*access_acl;
	struct perm_acl*default_acl;
	file_type type;
	file_times times;
	int64_t birth;
	optical_extent*extents;
	size_t extent_count;
	size_t extent_capacity;
	uint8_t*inline_data;
	size_t inline_size;
	char*link;
	struct address_space mapping;
#ifdef CONFIG_FULL_SELFTEST
	bool test_fail_batch;
	void(*test_before_accept)(optical_node*node);
#endif
	/*
	 * Data that is not a list of extents, such as compressed files: read
	 * fills exactly length bytes at offset, both already inside size.
	 * release frees private when the last reference goes.
	 */
	int(*read)(optical_node*node,uint64_t offset,void*data,size_t length);
	void(*release)(optical_node*node);
	void*private;
};

header_func uint16_t optical_le16(const void*data){
	const uint8_t*p=data;
	return (uint16_t)p[0]|((uint16_t)p[1]<<8);
}

header_func uint32_t optical_le32(const void*data){
	const uint8_t*p=data;
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}

header_func uint64_t optical_le64(const void*data){
	const uint8_t*p=data;
	return optical_le32(p)|((uint64_t)optical_le32(p+4)<<32);
}

extern int optical_check_media(optical_super*super);
extern int optical_probe_read(void*source,uint64_t offset,void*data,size_t length);
extern int optical_read(optical_super*super,uint64_t offset,void*data,size_t length);
extern optical_node*optical_node_new(optical_super*super,uint64_t location);
extern optical_node*optical_node_get(optical_node*node);
extern void optical_node_put(optical_node*node);
extern int optical_node_extent(optical_node*node,uint64_t offset,uint64_t length,bool hole);
extern int optical_node_read(optical_node*node,uint64_t offset,void*data,size_t length,size_t*done);
extern const struct address_space_operations optical_aops;
extern int optical_cached_read(file*fo,uint64_t offset,void*data,size_t length,size_t*done);
extern int optical_utf8(uint32_t codepoint,char*text,size_t capacity,size_t*length);
extern int optical_lz4_decompress(const uint8_t*input,size_t input_size,uint8_t*output,size_t capacity,size_t*produced);
extern int optical_utf16_to_utf8(const uint16_t*input,size_t units,char*text,size_t capacity,size_t*length);
extern int optical_utf8_to_utf16(const char*text,uint16_t*output,size_t capacity,size_t*units);
extern bool optical_option(const char*options,const char*name);
extern int64_t optical_time(unsigned year,unsigned month,unsigned day,unsigned hour,unsigned minute,unsigned second,int timezone);
extern int optical_mount(filesystem*fs,file*root,const optical_format*format);
extern int optical_mount_mode(filesystem*fs,file*root,const optical_format*format,bool exclusive);
extern int optical_umount(filesystem*fs);
extern int optical_open(file*parent,file**output,const char*name,file_flag flags);
extern int optical_lookup(file*parent,optical_node*directory,file**output,const char*name);
extern int optical_close(file*node);
extern int optical_readdir(file*directory,size_t index,char*name,size_t capacity,file_dirent_info*info);
extern int optical_file_read(
	file*node,void*data,size_t length,size_t*done,off_t*pos
);
extern int optical_file_size(file*node,size_t*size);
extern int optical_metadata(file*node,file_metadata*metadata);
extern int optical_get_perm(file*node,file_perm*perm);
extern int optical_get_default_acl(file*node,struct perm_acl**acl);
extern int optical_times(file*node,file_times*times);
extern int optical_readlink(file*node,char*target,size_t capacity,size_t*used);
extern int optical_statfs(filesystem*fs,struct statfs*stats);
extern int optical_label(filesystem*fs,char*label,size_t capacity);

extern void*optical_inode_get(file*fo);
extern void optical_inode_put(void*data);
extern int optical_lookup_check(file*parent,optical_node*node);
extern bool optical_d_revalidate(file*parent,struct inode*node,uint64_t time);
extern int optical_open_inode(file*parent,file**out,const char*name,struct inode*node,file_flag flags);

#define OPTICAL_DRIVER(_name,_magic,_mount,_probe) \
	OPTICAL_DRIVER_OPTIONS(_name,_magic,_mount,_probe,false)

#define OPTICAL_DRIVER_OPTIONS(_name,_magic,_mount,_probe,_options) { \
	OPTICAL_DRIVER_FIELDS(_name,_magic,_mount,_probe,_options,false) \
}

#define OPTICAL_DRIVER_ACL(_name,_magic,_mount,_probe,_options) { \
	OPTICAL_DRIVER_FIELDS(_name,_magic,_mount,_probe,_options,true) \
}

#define OPTICAL_DRIVER_FIELDS(_name,_magic,_mount,_probe,_options,_acl) \
	.name=(_name), \
	.sign=(_magic), \
	.supports_acl=(_acl), \
	.requires_device=true, \
	.accepts_options=(_options), \
	.fs_probe=(_probe), \
	.fs_mount=(_mount), \
	.fs_inode_get=optical_inode_get, \
	.fs_inode_put=optical_inode_put, \
	.fs_open_inode=optical_open_inode, \
	.fs_d_revalidate=optical_d_revalidate, \
	.fs_umount=optical_umount, \
	.fs_open=optical_open, \
	.fs_close=optical_close, \
	.fs_readdir=optical_readdir, \
	.fs_read=optical_file_read, \
	.fs_get_size=optical_file_size, \
	.fs_get_metadata=optical_metadata, \
	.fs_get_perm=optical_get_perm, \
	.fs_get_default_acl=optical_get_default_acl, \
	.fs_get_times=optical_times, \
	.fs_readlink=optical_readlink, \
	.fs_statfs=optical_statfs, \
	.fs_get_label=optical_label,

#endif
