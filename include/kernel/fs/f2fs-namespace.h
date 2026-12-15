/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FS_F2FS_NAMESPACE_H
#define KERNEL_FS_F2FS_NAMESPACE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>
#include <kernel/fs/filesystem.h>
#include <kernel/fs/fscrypt.h>
#include <kernel/fs/unicode.h>
#include <kernel/fs/f2fs-ns-store.h>
typedef struct f2fs_ns_store f2fs_ns_store;
typedef struct optical_super optical_super;

/* The namespace layer deliberately knows only the stable F2FS wire pieces.
 * Segment allocation, NAT/SIT/SSA and checkpoint ownership stays with P2a. */
#define F2FS_NS_BLOCK_SIZE 4096U
#define F2FS_NS_SLOT_SIZE 8U
#define F2FS_NS_DENTRY_SIZE 11U
#define F2FS_NS_NAME_MAX 255U
#define F2FS_NS_REG_BITMAP_SIZE 27U
#define F2FS_NS_REG_RESERVED_SIZE 3U
#define F2FS_NS_REG_SLOTS 214U
#define F2FS_NS_INLINE_MIN_SIZE 40U

#define F2FS_NS_XATTR_MAGIC 0xf2f52011U
#define F2FS_NS_XATTR_HEADER_SIZE 24U
#define F2FS_NS_XATTR_INDEX_USER 1U
#define F2FS_NS_XATTR_INDEX_POSIX_ACL_ACCESS 2U
#define F2FS_NS_XATTR_INDEX_POSIX_ACL_DEFAULT 3U
#define F2FS_NS_XATTR_INDEX_SECURITY 6U
#define F2FS_NS_XATTR_INDEX_ENCRYPTION 9U
#define F2FS_NS_XATTR_INDEX_VERITY 11U
#define F2FS_NS_XATTR_CONTEXT_NAME "c"

#define F2FS_NS_XATTR_CREATE 0x01U
#define F2FS_NS_XATTR_REPLACE 0x02U

#define F2FS_NS_COMMIT_CHECKPOINT 0x01U
#define F2FS_NS_CREATE_DIRECTORY 0x01U

#define F2FS_NS_MAX_PARENT_DEPTH 64U

struct f2fs_ns_name{
	uint8_t bytes[F2FS_NS_NAME_MAX];
	uint8_t folded[F2FS_NS_NAME_MAX];
	size_t length;
	size_t folded_length;
	uint32_t hash;
	fscrypt_nokey_name nokey;
	bool encrypted,no_key,casefolded;
};

typedef struct f2fs_ns_entry{
	uint32_t hash;
	uint32_t ino;
	uint16_t name_length;
	uint8_t type;
	uint16_t slot;
	uint8_t name[F2FS_NS_NAME_MAX];
}f2fs_ns_entry;

typedef struct f2fs_ns_dir_view{
	uint8_t*data;
	size_t bytes;
	size_t bitmap_bytes;
	size_t reserved_bytes;
	size_t slots;
	bool inline_dir;
}f2fs_ns_dir_view;

struct f2fs_ns_inode{
	uint32_t ino;
	uint32_t parent_ino;
	mode_t mode;
	uint32_t links;
	uint32_t flags;
	uint64_t size;
	uint8_t inline_flags;
	uint8_t inline_xattr_words;
	uint8_t dir_level;
	uint8_t dir_depth;
	bool encrypted;
	file_times times;
};

struct f2fs_ns_dir_info{
	uint32_t blocks;
	uint8_t dir_level;
	uint8_t dir_depth;
	bool inline_dir;
	size_t inline_bytes;
};

/* Exact F2FS directory hash and two-level bucket geometry. */
extern int f2fs_ns_prepare_name(const uint8_t*name,size_t length,
	f2fs_ns_name*prepared);
extern int f2fs_ns_hash_name(const uint8_t*name,size_t length,uint32_t*hash);
extern int f2fs_ns_decrypt_symlink_target(const fscrypt_inode_info*crypto,
	const void*payload,size_t payload_size,char*target,size_t capacity,
	size_t*used);
extern unsigned f2fs_ns_bucket_count(unsigned level,unsigned dir_level);
extern unsigned f2fs_ns_bucket_blocks(unsigned level);
extern int f2fs_ns_dir_block_index(unsigned level,unsigned dir_level,
	unsigned bucket,unsigned*index);

/* Directory block and inline-dentry codec. */
extern int f2fs_ns_dir_view_init(f2fs_ns_dir_view*view,void*data,size_t bytes,
	bool inline_dir);
extern int f2fs_ns_dir_lookup(const f2fs_ns_dir_view*view,
	const f2fs_ns_name*name,f2fs_ns_entry*entry);
extern int f2fs_ns_dir_lookup_prepared(const f2fs_ns_dir_view*view,
	const f2fs_ns_name*name,const fscrypt_inode_info*crypto,
	const fs_unicode_map*unicode,bool strict,f2fs_ns_entry*entry);
extern int f2fs_ns_dir_next(const f2fs_ns_dir_view*view,uint16_t*cursor,
	f2fs_ns_entry*entry);
extern int f2fs_ns_dir_insert(f2fs_ns_dir_view*view,uint32_t ino,uint8_t type,
	const f2fs_ns_name*name,uint16_t*slot);
extern int f2fs_ns_dir_insert_prepared(f2fs_ns_dir_view*view,uint32_t ino,
	uint8_t type,const f2fs_ns_name*name,const fscrypt_inode_info*crypto,
	const fs_unicode_map*unicode,bool strict,uint16_t*slot);
extern int f2fs_ns_dir_remove(f2fs_ns_dir_view*view,const f2fs_ns_name*name,
	f2fs_ns_entry*removed);
extern int f2fs_ns_dir_replace(f2fs_ns_dir_view*view,const f2fs_ns_name*name,
	uint32_t ino,uint8_t type);
extern bool f2fs_ns_dir_empty(const f2fs_ns_dir_view*view);
extern int f2fs_ns_dir_convert(const void*source,size_t source_bytes,
	void*target,size_t target_bytes);

/* F2FS xattr and fscrypt context framing. */
extern int f2fs_ns_xattr_validate(const void*data,size_t bytes,size_t*used);
extern int f2fs_ns_xattr_get(const void*data,size_t bytes,uint8_t index,
	const uint8_t*name,size_t name_length,void*out,size_t capacity,size_t*used);
extern int f2fs_ns_xattr_set(void*data,size_t capacity,uint8_t index,
	const uint8_t*name,size_t name_length,const void*value,size_t value_length,
	unsigned flags,size_t*used);
extern int f2fs_ns_xattr_remove(void*data,size_t capacity,uint8_t index,
	const uint8_t*name,size_t name_length,size_t*used);
/* F2FS stores inline and external xattrs as separate lists. These helpers
 * apply one logical update across both lists without crossing a terminator. */
extern int f2fs_ns_xattr_segments_get(const void*inline_data,size_t inline_size,
	const void*external_data,size_t external_size,uint8_t index,
	const uint8_t*name,size_t name_length,void*out,size_t capacity,size_t*used);
extern int f2fs_ns_xattr_segments_update(const void*inline_data,size_t inline_size,
	const void*external_data,size_t external_size,void*inline_output,
	void*external_output,uint8_t index,const uint8_t*name,size_t name_length,
	const void*value,size_t value_length,unsigned flags,bool remove,
	size_t*inline_used,size_t*external_used);
extern int f2fs_ns_validate_context(const void*data,size_t bytes,
	fscrypt_context_info*context);
/* Hash the filesystem-folded plaintext name; F2FS stores the low 32 bits. */
extern int f2fs_ns_casefold_hash(const fscrypt_inode_info*crypto,
	const void*folded,size_t length,uint32_t*hash);
extern int f2fs_ns_casefold_name(const fs_unicode_map*unicode,
	const uint8_t*name,size_t length,bool strict,
	uint8_t folded[F2FS_NS_NAME_MAX],size_t*folded_length);

/* Build P2b's hook table for one operation and register it with the P2a
 * store. The caller keeps both objects alive until the operation ends. */
extern int f2fs_ns_store_bind(struct f2fs_ns_store*store,
	struct optical_super*super,
	f2fs_ns_store_ops*ops);
/* Recreate a directory entry from an fsync recovery inode.  The name is the
 * on-disk byte string and the directory hash is derived from its parent. */
extern int f2fs_ns_recover_dentry(struct optical_super*super,struct f2fs_tx*tx,
	uint32_t parent,const uint8_t*name,size_t length,uint32_t ino,mode_t mode,
	uint32_t*victim,bool*victim_directory);

/* Namespace operations.  All names are userspace names; prepare_name is the
 * only place where fscrypt filename encryption and directory hashing enter. */
extern int f2fs_ns_lookup(const f2fs_ns_store_ops*ops,uint32_t dir,
	const uint8_t*name,size_t length,f2fs_ns_entry*entry);
extern int f2fs_ns_readdir(const f2fs_ns_store_ops*ops,uint32_t dir,
	size_t index,char*name,size_t capacity,file_dirent_info*dirent);
extern int f2fs_ns_create(const f2fs_ns_store_ops*ops,uint32_t parent,
	const uint8_t*name,size_t length,mode_t mode,uint32_t flags,
	f2fs_ns_inode*created);
extern int f2fs_ns_symlink(const f2fs_ns_store_ops*ops,uint32_t parent,
	const uint8_t*name,size_t length,const uint8_t*target,size_t target_length,
	f2fs_ns_inode*created);
extern int f2fs_ns_link(const f2fs_ns_store_ops*ops,uint32_t parent,
	const uint8_t*name,size_t length,uint32_t source);
extern int f2fs_ns_unlink(const f2fs_ns_store_ops*ops,uint32_t parent,
	const uint8_t*name,size_t length,bool directory);
/* VFS handles pass the inode identity captured at open time. A non-zero
 * expected inode makes replacement of a stale path fail with ESTALE. */
extern int f2fs_ns_unlink_expected(const f2fs_ns_store_ops*ops,uint32_t parent,
	const uint8_t*name,size_t length,uint32_t expected_ino,bool directory);
extern int f2fs_ns_rename(const f2fs_ns_store_ops*ops,uint32_t old_parent,
	const uint8_t*old_name,size_t old_length,uint32_t new_parent,
	const uint8_t*new_name,size_t new_length);
extern int f2fs_ns_rename_expected(const f2fs_ns_store_ops*ops,uint32_t old_parent,
	const uint8_t*old_name,size_t old_length,uint32_t expected_ino,
	uint32_t new_parent,const uint8_t*new_name,size_t new_length);
extern int f2fs_ns_rename_expected_target(const f2fs_ns_store_ops*ops,
	uint32_t old_parent,const uint8_t*old_name,size_t old_length,
	uint32_t expected_ino,bool target_present,uint32_t target_ino,
	uint32_t new_parent,const uint8_t*new_name,size_t new_length);
extern int f2fs_ns_truncate(const f2fs_ns_store_ops*ops,uint32_t ino,
	uint64_t size);
extern int f2fs_ns_set_xattr(const f2fs_ns_store_ops*ops,uint32_t ino,
	uint8_t index,const uint8_t*name,size_t name_length,const void*value,
	size_t value_length,unsigned flags);
extern int f2fs_ns_remove_xattr(const f2fs_ns_store_ops*ops,uint32_t ino,
	uint8_t index,const uint8_t*name,size_t name_length);
extern int f2fs_ns_set_acl(const f2fs_ns_store_ops*ops,uint32_t ino,bool default_acl,
	const void*value,size_t value_length,unsigned flags);
extern int f2fs_ns_sync(const struct f2fs_ns_store*store);

#endif
