/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Small ext2/ext3/ext4 disk-format driver.
 */

#ifndef KERNEL_FS_EXT4_EXT4_H
#define KERNEL_FS_EXT4_EXT4_H
#define TAG "ext4"
#include<assert.h>
#include<avltree.h>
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
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/fscrypt.h>
#include<kernel/fs/metadata.h>
#include<kernel/storage/block.h>
#include<kernel/fs/buffer.h>
#include<kernel/storage/block-registry.h>
#include<kernel/mm/filemap.h>

#define EXT_MAGIC                 0xef53
#define EXT_ROOT_INO              2U
#define EXT_RESIZE_INO            7U
#define EXT_GOOD_OLD_INODE_SIZE   128U
#define EXT_MIN_BLOCK_SIZE        1024U
#define EXT_MAX_BLOCK_SIZE        65536U
#define EXT_VALID_FS              0x0001
#define EXT_ERROR_FS              0x0002

#define EXT_COMPAT_HAS_JOURNAL    0x0004U
#define EXT_COMPAT_RESIZE_INODE   0x0010U
#define EXT_COMPAT_DIR_INDEX      0x0020U
#define EXT_COMPAT_SPARSE_SUPER2  0x0200U
#define EXT_COMPAT_STABLE_INODES  0x0800U
#define EXT_COMPAT_ORPHAN_FILE    0x1000U
#define EXT_TX_MAX_BLOCKS         2048U

#define EXT_RO_SPARSE_SUPER       0x0001U
#define EXT_RO_LARGE_FILE         0x0002U
#define EXT_RO_BTREE_DIR          0x0004U
#define EXT_RO_HUGE_FILE          0x0008U
#define EXT_RO_GDT_CSUM           0x0010U
#define EXT_RO_DIR_NLINK          0x0020U
#define EXT_RO_EXTRA_ISIZE        0x0040U
#define EXT_RO_QUOTA              0x0100U
#define EXT_RO_BIGALLOC           0x0200U
#define EXT_RO_METADATA_CSUM      0x0400U
#define EXT_RO_READONLY           0x1000U
#define EXT_RO_PROJECT            0x2000U
#define EXT_RO_VERITY             0x8000U
#define EXT_RO_ORPHAN_PRESENT     0x10000U
/* The write gate refuses these, so gated mounts must not recover them either. */
#define EXT_RO_WRITE_REFUSED      (EXT_RO_GDT_CSUM|EXT_RO_QUOTA|EXT_RO_BIGALLOC|\
	EXT_RO_READONLY|EXT_RO_PROJECT|EXT_RO_VERITY|EXT_RO_ORPHAN_PRESENT)
#define EXT_LINK_MAX              65000U
#define EXT4_JOURNAL_SCAN_BLOCKS  10240000U

#define EXT_INCOMPAT_COMPRESSION  0x0001U
#define EXT_INCOMPAT_FILETYPE     0x0002U
#define EXT_INCOMPAT_RECOVER      0x0004U
#define EXT_INCOMPAT_JOURNAL_DEV  0x0008U
#define EXT_INCOMPAT_META_BG      0x0010U
#define EXT_INCOMPAT_EXTENTS      0x0040U
#define EXT_INCOMPAT_64BIT        0x0080U
#define EXT_INCOMPAT_MMP          0x0100U
#define EXT_INCOMPAT_FLEX_BG      0x0200U
#define EXT_INCOMPAT_EA_INODE     0x0400U
#define EXT_INCOMPAT_DIRDATA      0x1000U
#define EXT_INCOMPAT_CSUM_SEED    0x2000U
#define EXT_INCOMPAT_LARGEDIR     0x4000U
#define EXT_INCOMPAT_INLINE_DATA  0x8000U
#define EXT_INCOMPAT_ENCRYPT      0x10000U
#define EXT_INCOMPAT_CASEFOLD     0x20000U

#define EXT_EXTENTS_FL            0x00080000U
#define EXT_INDEX_FL              0x00001000U
#define EXT_CASEFOLD_FL           0x40000000U
#define EXT_HUGE_FILE_FL          0x00040000U
#define EXT_INLINE_DATA_FL        0x10000000U
#define EXT_ENCRYPT_FL            0x00000800U

#define EXT_NDIR_BLOCKS           12U
#define EXT_IND_BLOCK             12U
#define EXT_DIND_BLOCK            13U
#define EXT_TIND_BLOCK            14U
#define EXT_N_BLOCKS              15U
#define EXT_EXT_MAGIC             0xf30aU
#define EXT_MAX_EXTENT_DEPTH      5U
#define EXT_XATTR_MAGIC           0xea020000U
#define EXT_CSUM_TYPE_CRC32C      1U
#define EXT_SUPER_CSUM_OFF        1020U
#define EXT_SUPER_CSUM_TYPE_OFF   373U
#define EXT_SUPER_CSUM_SEED_OFF   624U
#define EXT_INODE_CSUM_LO         124U
#define EXT_INODE_CSUM_HI         130U
#define EXT_DIR_TAIL_SIZE         12U
#define EXT_DIR_TAIL_TYPE         0xdeU
#define EXT_BG_INODE_UNINIT       0x0001U
#define EXT_BG_BLOCK_UNINIT       0x0002U
#define EXT_QUOTA_MAGIC_USR       0xd9c01f11U
#define EXT_QUOTA_MAGIC_GRP       0xd9c01927U
#define EXT_QUOTA_VERSION         1U
#define EXT_QUOTA_BLOCK_SIZE      1024U
#define EXT_QUOTA_TREE_ROOT       1U
#define EXT_QUOTA_TREE_DEPTH      4U

#define EXT_FT_UNKNOWN            0U
#define EXT_FT_REG_FILE           1U
#define EXT_FT_DIR                2U
#define EXT_FT_CHRDEV             3U
#define EXT_FT_BLKDEV             4U
#define EXT_FT_FIFO               5U
#define EXT_FT_SOCK               6U
#define EXT_FT_SYMLINK            7U

typedef struct ext_super ext_super;
typedef struct ext_node ext_node;
typedef struct ext_group ext_group;
typedef struct ext_dirloc ext_dirloc;
typedef struct ext_dir_cursor ext_dir_cursor;
typedef struct ext_tx_block ext_tx_block;

struct ext_group{
	uint64_t block_bitmap;
	uint64_t inode_bitmap;
	uint64_t inode_table;
	uint32_t block_bitmap_csum;
	uint32_t inode_bitmap_csum;
	bool block_bitmap_dirty;
	bool inode_bitmap_dirty;
	uint32_t free_blocks;
	uint32_t free_inodes;
	uint32_t used_dirs;
	uint32_t itable_unused;
	uint16_t flags;
};

#include"../core/node-index.h"

struct ext_node{
	fs_node_entry index;
	ext_super*sb;
	uint32_t ino;
	uid_t uid;
	gid_t gid;
	unsigned refs;
	bool unlinked;
	bool orphan;
	/* The last transaction to change orphan or quota_counted, and what they were before it. */
	uint64_t txn_id;
	bool txn_orphan;
	bool txn_quota_counted;
	bool has_btime;
	uint16_t mode;
	uint16_t links;
	uint32_t flags;
	uint64_t size;
	uint64_t map_blocks;
	uint64_t sectors;
	uint64_t file_acl;
	fscrypt_context_info crypt;
	uint32_t block[EXT_N_BLOCKS];
	uint32_t parent_ino;
	uint32_t projid;
	uint32_t csum_seed;
	uint32_t dtime;
	uint64_t dir_version;
	ext_dir_cursor*dir_cursor;
	uint32_t atime_nsec;
	uint32_t mtime_nsec;
	uint32_t ctime_nsec;
	uint32_t btime_nsec;
	int64_t atime;
	int64_t mtime;
	int64_t ctime;
	int64_t btime;
	uint64_t quota_sectors;
	bool quota_counted;
	char name[FILE_NAME_MAX];
	struct address_space mapping;
};

struct ext_tx_block{
	uint64_t block;
	uint8_t*data;
};

typedef struct ext_block_range{
	uint64_t start;
	uint64_t count;
}ext_block_range;

struct ext_super{
	struct buffer_writeback buffers;
	gendisk*disk;
	uint64_t media_generation;
	filesystem*fs;
	mutex lock;
	bool claimed;
	bool shared_claim;
	sector_t claim_start;
	sector_t claim_count;
	bool read_only;
	bool intrinsic_read_only;
	bool fallback_read_only;
	/* A runtime consistency error keeps the volume dirty across shutdown. */
	bool error_seen;
	/* The clean marker itself failed and may be retried once. */
	bool clean_retry;
	/* A failed error marker write is retried by one more teardown. */
	bool marker_retried;
	bool write_requested;
	const char*read_only_reason;
	bool has_filetype;
	bool has_extents;
	bool has_64bit;
	bool mounted_dirty;
	bool recovering;
	bool txn_failed;
	bool io_failed;
	bool corruption_seen;
	bool error_pending;
	uint32_t csum_seed;
	uint32_t block_size;
	uint32_t inode_size;
	uint32_t desc_size;
	uint32_t gdt_blocks;
	uint16_t reserved_gdt_blocks;
	uint32_t first_ino;
	uint32_t first_data_block;
	uint32_t blocks_per_group;
	uint32_t inodes_per_group;
	uint32_t group_count;
	uint32_t inode_count;
	uint64_t blocks_count;
	uint64_t free_blocks;
	uint64_t reserved_blocks;
	uint32_t free_inodes;
	uint32_t compat;
	uint32_t incompat;
	uint32_t ro_compat;
	uint8_t raw_super[1024];
	fscrypt_keyring keys;
	avl_root crypt_nonces;
	ext_group*groups;
	fs_node_index nodes;
	ext_node*root;
	bool has_journal;
	bool has_quota;
	bool journal_active;
	ext_node*journal;
	ext_node*quota_usr;
	ext_node*quota_grp;
	uint32_t journal_inum;
	uint32_t journal_first;
	uint32_t journal_maxlen;
	uint32_t journal_sequence;
	uint32_t journal_start;
	uint32_t journal_features;
	uint32_t journal_block_size;
	uint32_t journal_errno;
	ext_block_range*journal_ranges;
	size_t journal_range_count;
	size_t journal_range_capacity;
	unsigned txn_depth;
	ext_tx_block*tx_blocks;
	size_t tx_count;
	size_t tx_capacity;
	/* The superblock as the outermost transaction began, for undoing it. */
	uint8_t txn_super[1024];
	uint64_t txn_free_blocks;
	uint32_t txn_free_inodes;
	uint64_t txn_id;
	bool txn_undo;
};

struct ext_dirloc{
	uint32_t ino;
	uint32_t logical;
	uint32_t offset;
	uint32_t rec_len;
	uint8_t name_len;
	uint8_t file_type;
	char name[FILE_NAME_MAX];
};

header_func uint16_t ext_get_le16(const void*p){
	const uint8_t*b=p;
	return (uint16_t)b[0]|((uint16_t)b[1]<<8);
}

header_func uint32_t ext_get_le32(const void*p){
	const uint8_t*b=p;
	return (uint32_t)b[0]|((uint32_t)b[1]<<8)|
		((uint32_t)b[2]<<16)|((uint32_t)b[3]<<24);
}

header_func uint64_t ext_get_le64(const void*p){
	return ext_get_le32(p)|((uint64_t)ext_get_le32((const uint8_t*)p+4)<<32);
}

header_func void ext_put_le16(void*p,uint16_t v){
	uint8_t*b=p;b[0]=(uint8_t)v,b[1]=(uint8_t)(v>>8);
}

header_func void ext_put_le32(void*p,uint32_t v){
	uint8_t*b=p;
	b[0]=(uint8_t)v,b[1]=(uint8_t)(v>>8);
	b[2]=(uint8_t)(v>>16),b[3]=(uint8_t)(v>>24);
}

header_func void ext_put_le64(void*p,uint64_t v){
	ext_put_le32(p,(uint32_t)v);
	ext_put_le32((uint8_t*)p+4,(uint32_t)(v>>32));
}

header_func uint16_t ext_dir_min_rec(unsigned len){
	return (uint16_t)((8U+len+3U)&~3U);
}

header_func ext_super*ext_file_super(file*fo){
	return fo&&fo->fs?fo->fs->userdata:NULL;
}

header_func ext_node*ext_file_node(file*fo){
	return fo?fo->userdata:NULL;
}

header_func bool ext_node_is_dir(const ext_node*n){
	return n&&(n->mode&S_IFMT)==S_IFDIR;
}

header_func bool ext_node_is_symlink(const ext_node*n){
	return n&&(n->mode&S_IFMT)==S_IFLNK;
}

header_func bool ext_node_fast_symlink(const ext_node*n){
	uint64_t acl_sectors;
	if(!ext_node_is_symlink(n)||n->size>sizeof(n->block))return false;
	acl_sectors=n->file_acl?n->sb->block_size/512U:0;
	return n->sectors==acl_sectors;
}

header_func bool ext_power_of(uint32_t value,uint32_t base){
	if(!value)return false;
	while(value>1){
		if(value%base)return false;
		value/=base;
	}
	return true;
}

header_func bool ext_group_has_super(ext_super*sb,uint32_t group){
	if(!group)return true;
	if(sb->compat&EXT_COMPAT_SPARSE_SUPER2)
		return group==ext_get_le32(sb->raw_super+588)||
			group==ext_get_le32(sb->raw_super+592);
	if(group<=1||!(sb->ro_compat&EXT_RO_SPARSE_SUPER))return true;
	if(!(group&1U))return false;
	return ext_power_of(group,3)||ext_power_of(group,5)||ext_power_of(group,7);
}

header_func bool ext_fixed_metadata_block(ext_super*sb,uint64_t block){
	uint64_t rel,first,prefix;
	uint32_t group;
	if(block<sb->first_data_block||block>=sb->blocks_count)return true;
	rel=block-sb->first_data_block;
	group=(uint32_t)(rel/sb->blocks_per_group);
	if(group>=sb->group_count||!ext_group_has_super(sb,group))return false;
	first=(uint64_t)sb->first_data_block+(uint64_t)group*sb->blocks_per_group;
	prefix=1+(uint64_t)sb->gdt_blocks+sb->reserved_gdt_blocks;
	return block>=first&&block-first<prefix;
}

extern int ext_raw_read(ext_super*sb,uint64_t off,void*data,size_t len);
extern int ext_super_error_marker(ext_super*sb,bool*retryable);
extern int ext_file_getxattr(file *fo, const char *name, void *value,
			     size_t size, size_t *len);
extern int ext_file_listxattr(file *fo, char *list, size_t size, size_t *len);
extern int ext_file_removexattr(file *fo, const char *name);
extern int ext_file_get_perm(file*fo,file_perm*perm);
extern int ext_file_set_perm(file*fo,unsigned what,const file_perm*perm);
extern int ext_file_get_default_acl(file*fo,struct perm_acl**acl);
extern int ext_raw_write(ext_super*sb,uint64_t off,const void*data,size_t len);
extern int ext_bitmap_store(ext_super*sb,uint64_t block,const void*data);
extern uint32_t ext_crc32c(uint32_t crc,const void*data,size_t length);
extern uint16_t ext_crc16(uint16_t crc,const void*data,size_t length);
extern int ext_checksum_init(ext_super*sb);
extern uint32_t ext_inode_csum_seed(ext_super*sb,uint32_t ino,uint32_t generation);
extern int ext_inode_csum_verify(ext_node*node,const uint8_t*raw);
extern void ext_inode_csum_set(ext_node*node,uint8_t*raw);
extern int ext_xattr_csum_verify(ext_super*sb,uint64_t block,const uint8_t*raw);
extern void ext_xattr_csum_set(ext_super*sb,uint64_t block,uint8_t*raw);
extern int ext_extent_csum_verify(ext_node*node,const uint8_t*raw);
extern int ext_dir_csum_verify(ext_node*dir,const uint8_t*raw);
extern void ext_dir_csum_set(ext_node*dir,uint8_t*raw);
extern int ext_dir_dx_csum_verify(ext_node*dir,const uint8_t*raw);
extern void ext_super_csum_set(ext_super*sb);
extern uint16_t ext_group_csum(ext_super*sb,uint32_t group,const uint8_t*raw);
extern int ext_check_media(ext_super*sb);
extern void ext_nodes_destroy(ext_super*sb);
extern void*ext_inode_get(file*fo);
extern void ext_inode_put(void*data);
extern bool ext_d_revalidate(file*parent,struct inode*node,uint64_t time);
extern int ext_open_inode(file*parent,file**out,const char*name,struct inode*node,file_flag flags);
extern int ext_flush_media(ext_super*sb);
extern int ext_block_read(ext_super*sb,uint64_t block,void*data);
extern int ext_block_write(ext_super*sb,uint64_t block,const void*data);
extern int ext_block_write_direct(ext_super*sb,uint64_t block,const void*data);
extern int ext_meta_read(ext_super*sb,uint64_t off,void*data,size_t len);
extern int ext_meta_write(ext_super*sb,uint64_t off,const void*data,size_t len);
extern int ext_super_sync(ext_super*sb,bool clean);
extern int ext_group_sync(ext_super*sb,uint32_t group);
extern int ext_group_verify_bitmap(ext_super*sb,uint32_t group,bool block,
	const uint8_t*bitmap);
extern int ext_inode_read(ext_super*sb,uint32_t ino,ext_node*node);
extern int ext_inode_location(ext_super*sb,uint32_t ino,uint64_t*off,uint32_t*group_out,uint32_t*index_out);
extern int ext_inode_sync(ext_node*node);
extern int ext_inode_alloc(ext_super*sb,uint16_t mode,uint32_t parent,const char*name,ext_node**out);
extern int ext_inode_release(ext_node*node);
typedef enum ext_release_point{
	EXT_FAULT_NONE,
	EXT_FAULT_ORPHAN,
	EXT_FAULT_QUOTA,
}ext_release_point;
#ifdef CONFIG_SELFTEST
extern ext_release_point ext_test_release_fault;
#endif
extern int ext_inode_times_load(ext_node*node,const uint8_t*raw);
extern void ext_inode_times_store(const ext_node*node,uint8_t*raw);
extern void ext_inode_times_touch(ext_node*node,bool modify,bool change);
extern int ext_orphan_add(ext_node*node);
extern int ext_orphan_del(ext_node*node);
extern int ext_orphan_cleanup(ext_super*sb);
extern int ext_node_get(ext_super*sb,uint32_t ino,uint32_t parent,const char*name,ext_node**out);
extern ext_node*ext_node_ref(ext_node*node);
extern int ext_node_unref_locked(ext_node*node);
extern void ext_attach(file*fo,ext_node*node);
extern const struct address_space_operations ext_filemap_aops;
extern int ext_super_mount(filesystem*fs,file*root);
extern int ext_super_shutdown(filesystem*fs,bool*finished);
extern int ext_super_umount(filesystem*fs);
extern int ext_mount(file*at,gendisk*disk,const char*name,filesystem**out);
extern int ext_read_groups(ext_super*sb);
extern int ext_crypt_read_context(ext_node*node,const uint8_t*raw);
extern int ext_crypt_set_policy(ext_node*node,const fscrypt_policy_info*policy,const uint8_t*parent_nonce);
extern int ext_crypt_inherit(ext_node*dir,ext_node*node);
extern int ext_crypt_prepare(ext_node*node,bool contents,fscrypt_inode_info**info);
extern int ext_crypt_check_dir_key(ext_node*dir,const char*name,file_flag flags);
extern int ext_crypt_check_child(ext_node*dir,ext_node*node);
extern size_t ext_crypt_unit_size(const ext_node*node);
extern void ext_crypt_forget_nonce(ext_node*node);
extern void ext_crypt_clear_nonces(ext_super*sb);
extern int ext_journal_open(ext_super*sb,uint32_t inum);
extern int ext_journal_replay(ext_super*sb);
extern void ext_journal_release(ext_super*sb);
extern bool ext_journal_scan_limit_ok(ext_super*sb);
extern bool ext_journal_block(ext_super*sb,uint64_t block);
extern int ext_journal_clear_errno(ext_super*sb);
extern int ext_txn_preflight(ext_super*sb,uint64_t blocks);
extern int ext_txn_begin(ext_super*sb);
extern int ext_txn_commit(ext_super*sb);
extern void ext_txn_abort(ext_super*sb,int error);
/* Whether a transaction that fails so can be dropped, none of it on the media yet. */
extern bool ext_txn_can_undo(const ext_super*sb,int error);
/* Cached state as the media has it, once the blocks of a dropped transaction are gone. */
extern int ext_groups_reload(ext_super*sb);
extern int ext_nodes_reload(ext_super*sb);
extern int ext_quota_open(ext_super*sb);
extern void ext_quota_release(ext_super*sb);
extern int ext_quota_check_ids(ext_super*sb,uid_t uid,gid_t gid,uint32_t projid);
extern int ext_quota_account(ext_node*node,int64_t inodes,int64_t bytes);
extern int ext_quota_transfer(ext_node*node,uid_t old_uid,gid_t old_gid);
extern int ext_group_init_block_bitmap(ext_super*sb,uint32_t group);
extern int ext_group_init_inode_bitmap(ext_super*sb,uint32_t group);

extern int ext_block_alloc(ext_super*sb,uint64_t*block);
extern int ext_write_mapped(ext_node*node,uint32_t logical,size_t offset,const void*data,size_t len);
extern int ext_block_free(ext_super*sb,uint64_t block);
extern bool ext_data_block(ext_super*sb,uint64_t block);
extern void ext_node_del_sector(ext_node*node);
extern bool ext_dir_link_inc_allowed(ext_node*dir);
extern void ext_dir_link_inc(ext_node*dir);
extern void ext_dir_link_dec(ext_node*dir);
extern int ext_dir_check_mutable(ext_node*dir);
extern int ext_extent_header(const uint8_t*raw,size_t bytes,unsigned expected,uint16_t*entries,uint16_t*depth);
extern void ext_extent_root_load(ext_node*node,uint8_t raw[60]);
extern void ext_extent_root_store(ext_node*node,const uint8_t raw[60]);
header_func bool ext_node_deep_extent(ext_node*node){
	uint8_t raw[60];
	if(!node||!(node->flags&EXT_EXTENTS_FL))return false;
	ext_extent_root_load(node,raw);
	return ext_get_le16(raw+6)>0;
}
extern int ext_classic_clear_one(ext_node*node,uint32_t logical);
extern int ext_classic_drop_all(ext_node*node);
extern int ext_map_block(ext_node*node,uint32_t logical,bool create,uint64_t*physical,bool*unwritten);
extern int ext_map_preflight(ext_node*node,uint64_t first,uint64_t count,
	uint64_t*allocated,uint64_t*metadata);
extern int ext_map_file_block(ext_node*node,uint32_t logical,fscrypt_inode_info*key,uint64_t*physical,bool*unwritten);
extern int ext_publish_file_block(ext_node*node,uint32_t logical,uint64_t physical);
extern int ext_crypt_block(ext_node*node,fscrypt_inode_info*key,uint32_t logical,void*data,bool encrypt);
extern int ext_drop_blocks(ext_node*node,uint64_t first,bool all);
extern int ext_file_read(
	file*fo,void*buff,size_t len,size_t*done,off_t*pos
);
extern int ext_file_write(
	file*fo,const void*buff,size_t len,size_t*done,off_t*pos
);
extern int ext_file_truncate(file*fo,uint64_t size);
extern int ext_file_get_size(file*fo,size_t*size);
extern int ext_file_get_size64(file*fo,uint64_t*size);
extern int ext_file_get_metadata(file*fo,file_metadata*metadata);
extern int ext_file_check_metadata(file*fo,const file_metadata*metadata);
extern int ext_file_set_metadata(file*fo,const file_metadata*metadata);
extern int ext_file_get_perm(file*fo,file_perm*perm);
extern int ext_file_set_perm(file*fo,unsigned what,const file_perm*perm);
extern int ext_get_label(filesystem*fs,char*label,size_t capacity);
extern int ext_set_label(filesystem*fs,const char*label);
extern void ext_inode_initialize_times(ext_super*sb,uint8_t*raw);

extern int ext_dir_find(ext_node*dir,const char*name,ext_dirloc*out);
extern int ext_dir_nth(ext_node*dir,size_t index,ext_dirloc*out);
extern void ext_dir_cursor_destroy(ext_node*node);
extern int ext_dir_add(ext_node*dir,const char*name,uint32_t ino,uint8_t type,ext_dirloc*out);
extern int ext_dir_delete(ext_node*dir,const ext_dirloc*loc);
extern int ext_dir_replace(ext_node*dir,const ext_dirloc*loc,uint32_t ino,uint8_t type);
extern int ext_dir_empty(ext_node*dir);
extern int ext_dir_set_parent(ext_node*dir,uint32_t parent);
extern uint8_t ext_node_file_type(ext_node*node);
extern int ext_open_cb(file*parent,file**out,const char*name,file_flag flag);
extern int ext_create_cb(file*parent,file**out,const char*name,file_flag flag,const file_perm*perm);
extern int ext_symlink_cb(file*parent,file**out,const char*name,const char*target,const file_perm*perm);
extern int ext_readlink_cb(file*fo,char*target,size_t len,size_t*used);

extern fs_driver ext4_driver;
extern int ext_probe_metadata(void*source,fs_volume_metadata*metadata);
extern int ext_probe(void*source,bool*match);

#endif
