/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_FS_F2FS_NS_STORE_H
#define KERNEL_FS_F2FS_NS_STORE_H
#include <stdint.h>
#include <stddef.h>
#include <sys/stat.h>
#include <kernel/fs/fscrypt.h>

typedef struct f2fs_ns_inode f2fs_ns_inode;
typedef struct f2fs_ns_dir_info f2fs_ns_dir_info;
typedef struct f2fs_ns_name f2fs_ns_name;
typedef struct f2fs_ns_store_ops{
	void*ctx;
	int(*begin)(void*ctx);
	void(*abort)(void*ctx);
	int(*commit)(void*ctx,uint32_t flags);
	int(*inode_get)(void*ctx,uint32_t ino,f2fs_ns_inode*inode);
	int(*inode_create)(void*ctx,uint32_t parent,mode_t mode,f2fs_ns_inode*inode);
	int(*inode_write)(void*ctx,const f2fs_ns_inode*inode);
	int(*inode_drop)(void*ctx,uint32_t ino);
	int(*inode_orphan)(void*ctx,uint32_t ino);
	int(*dir_info)(void*ctx,uint32_t ino,f2fs_ns_dir_info*info);
	int(*dir_read)(void*ctx,uint32_t ino,uint32_t block,void*data,size_t bytes);
	int(*dir_write)(void*ctx,uint32_t ino,uint32_t block,const void*data,size_t bytes);
	int(*dir_resize)(void*ctx,uint32_t ino,uint64_t size);
	int(*dir_convert_inline)(void*ctx,uint32_t ino,const void*old_data,
		size_t old_bytes,void*new_data,size_t new_bytes);
	int(*data_write)(void*ctx,uint32_t ino,uint64_t offset,
		const void*data,size_t bytes);
	int(*data_truncate)(void*ctx,uint32_t ino,uint64_t size);
	int(*xattr_set)(void*ctx,uint32_t ino,uint8_t index,const uint8_t*name,
		size_t name_length,const void*value,size_t value_length,unsigned flags);
	int(*xattr_remove)(void*ctx,uint32_t ino,uint8_t index,const uint8_t*name,
		size_t name_length);
	int(*prepare_name)(void*ctx,uint32_t dir,const uint8_t*name,size_t length,
		f2fs_ns_name*prepared);
	int(*prepare_context)(void*ctx,uint32_t parent,uint32_t ino,
		fscrypt_context_info*context);
	int(*prepare_symlink)(void*ctx,uint32_t parent,const uint8_t*target,
		size_t length,uint8_t*out,size_t capacity,size_t*used);
}f2fs_ns_store_ops;
#endif
