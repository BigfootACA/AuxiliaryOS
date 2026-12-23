/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KERNEL_FS_FAT_FAT_H
#define KERNEL_FS_FAT_FAT_H
#define TAG "fat"
#include<assert.h>
#include<ctype.h>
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
#include<kernel/fs/metadata.h>
#include<kernel/storage/block.h>
#include<kernel/fs/buffer.h>
#include<kernel/storage/block-registry.h>
#include<kernel/fs/fat.h>

#define FAT_ATTR_READ_ONLY 0x01
#define FAT_ATTR_HIDDEN    0x02
#define FAT_ATTR_SYSTEM    0x04
#define FAT_ATTR_VOLUME    0x08
#define FAT_ATTR_DIRECTORY 0x10
#define FAT_ATTR_ARCHIVE   0x20
#define FAT_ATTR_LFN       0x0f
/* Marks an entry whose rename is not finished; see dir/mutation.c. */
#define FAT_ATTR_TRANSACTION 0x40U

#define FAT_DIRENT_SIZE 32U
#define FAT_LFN_LAST 0x40
#define FAT_DIRECTORY_ENTRIES_MAX 65536U

static inline bool fat_dotdot_valid(const uint8_t raw[FAT_DIRENT_SIZE]){
	if(raw[0]!='.'||raw[1]!='.')return false;
	for(unsigned i=2;i<11;i++)if(raw[i]!=' ')return false;
	if(!(raw[11]&FAT_ATTR_DIRECTORY))return false;
	return !(raw[11]&~(FAT_ATTR_READ_ONLY|FAT_ATTR_HIDDEN|FAT_ATTR_SYSTEM|
		FAT_ATTR_DIRECTORY|FAT_ATTR_ARCHIVE));
}

typedef enum fat_kind{
	FAT_KIND_12=12,
	FAT_KIND_16=16,
	FAT_KIND_32=32,
}fat_kind;

typedef struct fat_super fat_super;
typedef struct fat_node fat_node;
typedef struct fat_dirent fat_dirent;

struct fat_node{
	fat_node*next;
	fat_node*location_next;
	fat_node*inode_next;
	fat_super*sb;
	unsigned refs;
	bool root;
	bool directory;
	bool unlinked;
	uint8_t attr;
	uint8_t short_name[11];
	uint32_t start;
	uint32_t size;
	/* Location of the short directory entry, for persistent metadata. */
	uint32_t parent_cluster;
	uint32_t dir_index;
	uint8_t lfn_count;
	uint64_t ino;
	/* A cluster cursor across file operations, valid while read_start and
	 * read_chains still match the node and its volume. */
	uint32_t read_start;
	uint32_t read_index;
	uint32_t read_cluster;
	uint64_t read_chains;
	/* The same kind of cursor for directory slot lookups. */
	uint32_t dir_start;
	uint32_t dir_ordinal;
	uint32_t dir_cluster;
	uint64_t dir_chains;
	uint64_t scan_version;
	size_t scan_visible;
	uint32_t scan_index;
	bool scan_valid;
	uint32_t dir_cap_start;
	uint32_t dir_cap_clusters;
	uint32_t dir_cap_slots;
	uint64_t dir_cap_chains;
	bool dir_cap_valid;
	/* The chain breaks off, so the entries which were read are not all of them. */
	bool dir_cap_broken;
};

struct fat_super{
	gendisk*disk;
	uint64_t media_generation;
	mutex lock;
	fat_kind kind;
	bool read_only;
	bool intrinsic_read_only;
	bool fallback_read_only;
	/* A runtime consistency error keeps the volume dirty across shutdown. */
	bool error_seen;
	/* The clean marker itself failed and may be retried once. */
	bool clean_retry;
	/*
	 * The owner of the files on the media, as the mount asked for it:
	 * FAT keeps no owners of its own, so the mount names one.
	 */
	uid_t uid;
	gid_t gid;
	/*
	 * The bits the media's own permissions are narrowed by: the file
	 * mask for the files, the directory mask for the directories. The
	 * media says everybody may write; the mask says who may.
	 */
	uint32_t fmask;
	uint32_t dmask;
	unsigned recovery_depth;
	bool mirror_fats;
	bool was_dirty;
	bool no_recovery;
	bool free_count_valid;
	bool free_count_recounted;
	bool boot_state_valid;
	uint8_t rename_crash_stage;
	uint8_t write_crash_stage;
	uint32_t free_clusters;
	bool dirty;
	bool failed;
	bool crashed;
	int last_error;
	bool test_crash;
	bool shared_claim;
	sector_t claim_start;
	sector_t claim_count;
	uint8_t active_fat;
	bool claimed;
	uint16_t bytes_per_sector;
	uint8_t sectors_per_cluster;
	uint8_t fat_count;
	uint16_t reserved_sectors;
	uint16_t root_entries;
	uint16_t backup_boot;
	uint32_t total_sectors;
	uint32_t sectors_per_fat;
	uint32_t root_dir_sectors;
	uint32_t first_fat_sector;
	uint32_t first_root_sector;
	uint32_t first_data_sector;
	uint32_t data_clusters;
	uint32_t max_cluster;
	uint32_t root_cluster;
	uint32_t free_hint;
	uint16_t fsinfo_sector;
	uint64_t volume_bytes;
	uint64_t next_ino;
	fat_node*nodes;
	fat_node**location_index;
	fat_node**inode_index;
	size_t node_buckets;
	size_t node_count;
	fat_node*root;
	/* Counts table writes: any of them may move a node's chain. */
	uint64_t chains;
	uint64_t dir_version;
	uint64_t read_table_offset;
	size_t read_table_valid;
	uint8_t read_table[BLOCK_SECTOR_SIZE];
	/*
	 * The last directory cluster read, so a directory scan reads each cluster
	 * once instead of once per 32-byte slot. Any write invalidates it.
	 */
	uint8_t*dir_window;
	uint64_t dir_window_offset;
	bool dir_window_valid;
	struct buffer_writeback buffers;
};

struct fat_dirent{
	char name[FILE_NAME_MAX];
	uint8_t short_name[11];
	uint8_t attr;
	uint32_t start;
	uint32_t size;
	uint32_t parent_cluster;
	uint32_t index;
	uint8_t lfn_count;
};

header_func uint16_t fat_get_le16(const void*p){
	const uint8_t*b=p;
	return (uint16_t)b[0]|((uint16_t)b[1]<<8);
}

header_func uint32_t fat_get_le32(const void*p){
	const uint8_t*b=p;
	return (uint32_t)b[0]|((uint32_t)b[1]<<8)|
		((uint32_t)b[2]<<16)|((uint32_t)b[3]<<24);
}

header_func void fat_put_le16(void*p,uint16_t v){
	uint8_t*b=p;
	b[0]=(uint8_t)v,b[1]=(uint8_t)(v>>8);
}

header_func void fat_put_le32(void*p,uint32_t v){
	uint8_t*b=p;
	b[0]=(uint8_t)v,b[1]=(uint8_t)(v>>8);
	b[2]=(uint8_t)(v>>16),b[3]=(uint8_t)(v>>24);
}

header_func unsigned fat_boot_state_offset(fat_kind kind){
	return kind==FAT_KIND_32?65U:37U;
}

header_func bool fat_boot_state_valid(const uint8_t boot[512],fat_kind kind){
	unsigned signature=fat_boot_state_offset(kind)+1U;
	return boot[signature]==0x28U||boot[signature]==0x29U;
}

/* FAT12/16 have no high half: some systems keep extended attributes there. */
header_func uint32_t fat_dirent_start(const fat_super*sb,const uint8_t raw[FAT_DIRENT_SIZE]){
	uint32_t start=fat_get_le16(raw+26);
	if(sb->kind==FAT_KIND_32)start|=(uint32_t)fat_get_le16(raw+20)<<16;
	return start;
}

header_func fat_super*fat_file_super(file*fo){
	return fo&&fo->fs?fo->fs->userdata:NULL;
}

header_func fat_node*fat_file_node(file*fo){
	return fo?fo->userdata:NULL;
}

extern int fat_get_perm(file*fo,file_perm*perm);
extern mode_t fat_node_mode(const fat_node*node);

extern uint64_t fat_cluster_offset(fat_super*sb,uint32_t cluster);
extern bool fat_cluster_valid(fat_super*sb,uint32_t cluster);
extern bool fat_value_eoc(fat_super*sb,uint32_t value);
extern bool fat_value_bad(fat_super*sb,uint32_t value);
extern bool fat_value_reserved(fat_super*sb,uint32_t value);
extern int fat_raw_read(fat_super*sb,uint64_t off,void*data,size_t len);
extern int fat_meta_read(fat_super*sb,uint64_t off,void*data,size_t len);
extern int fat_meta_write(fat_super*sb,uint64_t off,const void*data,size_t len);
extern int fat_raw_write(fat_super*sb,uint64_t off,const void*data,size_t len);
extern int fat_raw_write_recovery(fat_super*sb,uint64_t off,const void*data,size_t len);
extern int fat_state_mark(fat_super*sb,bool dirty);
extern int fat_check_media(fat_super*sb);
extern void fat_nodes_destroy(fat_super*sb);
extern void*fat_inode_get(file*fo);
extern void fat_inode_put(void*data);
extern bool fat_d_revalidate(file*parent,struct inode*node,uint64_t time);
extern int fat_open_inode(file*parent,file**out,const char*name,struct inode*node,file_flag flags);
extern int fat_flush_media(fat_super*sb);
extern int fat_entry_get(fat_super*sb,uint32_t cluster,uint32_t*value);
extern int fat_entry_set(fat_super*sb,uint32_t cluster,uint32_t value);
extern int fat_chain_nth(fat_super*sb,uint32_t start,uint32_t index,uint32_t*out);
extern int fat_cluster_alloc(fat_super*sb,uint32_t*cluster);
extern int fat_chain_free(fat_super*sb,uint32_t start);
extern int fat_chain_resize(fat_node*node,uint32_t clusters);
extern int fat_zero_cluster(fat_super*sb,uint32_t cluster);
extern int fat_fsinfo_sync(fat_super*sb);
extern int fat_recount_free(fat_super*sb,uint32_t*free_count);
extern int fat_mirror_repair(fat_super*sb);
extern int fat_mirror_validate(fat_super*sb);
extern int fat_recover_dirty(fat_super*sb);
extern void fat_io_error(fat_super*sb,int r);
extern void fat_mark_crashed(fat_super*sb);

extern fat_node*fat_node_ref(fat_node*node);
extern int fat_node_unref_locked(fat_node*node);
extern fat_node*fat_node_get_locked(fat_super*sb,const fat_dirent*de);
extern uint64_t fat_dirent_ino_locked(fat_super*sb,const fat_dirent*de);
extern void fat_node_relocate_locked(fat_node*node,uint32_t parent,uint32_t index);
extern void fat_attach(file*fo,fat_node*node);

extern int fat_dir_slot_read(fat_super*sb,fat_node*dir,uint32_t index,uint8_t raw[32]);
extern int fat_dir_slot_write(fat_super*sb,fat_node*dir,uint32_t index,const uint8_t raw[32]);
extern int fat_dir_slot_write_recovery(fat_super*sb,fat_node*dir,uint32_t index,const uint8_t raw[32]);
extern int fat_dir_find(fat_node*dir,const char*name,fat_dirent*out);
extern int fat_dir_nth(fat_node*dir,size_t visible,fat_dirent*out);
extern bool fat_name_equal(const char*a,const char*b);
extern int fat_dir_create(fat_node*dir,const char*name,bool directory,fat_dirent*out);
extern int fat_dir_delete(fat_node*dir,const fat_dirent*de);
extern int fat_dir_update(fat_node*node);
extern int fat_dir_empty(fat_node*dir);
/* Report the slots of long names which no short entry completes. */
extern int fat_dir_orphan_slots(
	fat_node*dir,int(*report)(void*context,uint32_t parent,uint32_t index),void*context
);
extern int fat_dir_relocate(fat_node*node,fat_node*dir,const char*name,bool replace);
extern int fat_dir_exchange(fat_node*a,fat_node*b);
extern int fat_write_new_entry(
	fat_node*dir,const char*name,uint8_t attr,uint32_t start,uint32_t size,
	const uint8_t*metadata,uint32_t skip_index,uint32_t replace_index,
	fat_dirent*out
);

extern int fat_file_read(
	file*fo,void*buff,size_t len,size_t*done,off_t*pos
);
extern int fat_file_read_cached(
	file*fo,void*buff,size_t len,size_t*done,off_t*pos
);
extern int fat_file_write(
	file*fo,const void*buff,size_t len,size_t*done,off_t*pos
);
extern int fat_file_truncate(file*fo,uint64_t size);
extern int fat_file_get_size(file*fo,size_t*size);
extern int fat_file_get_metadata(file*fo,file_metadata*metadata);
extern int fat_file_get_short_name(file*fo,uint8_t out[11]);
extern int fat_file_check_metadata(file*fo,const file_metadata*metadata);
extern int fat_file_set_metadata(file*fo,const file_metadata*metadata);
extern void fat_metadata_stamp_now(uint8_t raw[32]);
extern int fat_get_label(filesystem*fs,char*label,size_t capacity);
extern int fat_set_label(filesystem*fs,const char*label);

extern fs_driver fat_driver;
extern int fat_probe(void*source,bool*match);
extern int fat_probe_metadata(void*source,fs_volume_metadata*metadata);
extern int fat_super_mount(filesystem*fs,file*root);
extern int fat_super_shutdown(filesystem*fs,bool*finished);
extern int fat_super_umount(filesystem*fs);
extern int fat_remount_readonly(filesystem*fs);
extern int fat_write_fallback(filesystem*fs);
extern int fat_mount_cb(filesystem*fs,file*root);

#endif
