/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FS_NTFS_NTFS_H
#define KERNEL_FS_NTFS_NTFS_H

#include"../optical/optical.h"

#define NTFS_MAGIC 0x5346544eU
#define NTFS_ROOT_INO 1U
#define NTFS_FIXUP_STRIDE 512U
#define NTFS_NAME_MAX 255U
#define NTFS_INDEX_MAX 65536U
#define NTFS_DIRECTORY_MAX (64U*1024U*1024U)
#define NTFS_DIRECTORY_ENTRIES_MAX 65536U
#define NTFS_ATTR_LIST_ENTRIES_MAX 256U
#define NTFS_ATTR_EXTERNAL_READS_MAX 64U
#define NTFS_ATTR_SEGMENTS_MAX 256U
#define NTFS_ATTR_MEMORY_MAX (16U*1024U*1024U)
#define NTFS_INDEX_NODES_MAX 4096U
#define NTFS_INDEX_BYTES_MAX (64U*1024U*1024U)

#define NTFS_ATTR_STANDARD 0x10U
#define NTFS_ATTR_LIST 0x20U
#define NTFS_ATTR_NAME 0x30U
#define NTFS_ATTR_LABEL 0x60U
#define NTFS_ATTR_VOLUME 0x70U
#define NTFS_ATTR_DATA 0x80U
#define NTFS_ATTR_ROOT 0x90U
#define NTFS_ATTR_ALLOC 0xa0U
#define NTFS_ATTR_REPARSE 0xc0U
#define NTFS_ATTR_END 0xffffffffU

#define NTFS_ATTR_COMPRESSED 0x0001U
#define NTFS_ATTR_ENCRYPTED 0x4000U
#define NTFS_ATTR_SPARSE 0x8000U

#define NTFS_FILE_READONLY 0x00000001U
#define NTFS_FILE_DIRECTORY 0x10000000U

#define NTFS_MFT_MFT 0U
#define NTFS_MFT_VOLUME 3U
#define NTFS_MFT_ROOT 5U
#define NTFS_MFT_UPCASE 10U

#define NTFS_REPARSE_MOUNT_POINT 0xa0000003U
#define NTFS_REPARSE_SYMLINK 0xa000000cU

typedef struct ntfs_run{
	uint64_t vcn;
	uint64_t lcn;
	uint64_t clusters;
	bool sparse;
}ntfs_run;

typedef struct ntfs_attr{
	uint32_t type;
	uint16_t flags;
	uint64_t vcn;
	uint64_t last_vcn;
	uint64_t allocated;
	uint64_t size;
	uint64_t valid;
	uint8_t compression;
	uint8_t*resident;
	size_t resident_size;
	ntfs_run*runs;
	size_t run_count;
}ntfs_attr;

typedef struct ntfs_volume{
	uint32_t bytes_per_sector;
	uint32_t sectors_per_cluster;
	uint32_t cluster_size;
	uint32_t record_size;
	uint32_t index_size;
	uint64_t mft_cluster;
	uint32_t serial;
	uint64_t total_sectors;
	uint64_t mft_size;
	uint64_t mft_records;
	uint64_t free_clusters;
	ntfs_run*mft_runs;
	size_t mft_run_count;
	uint16_t*upcase;
	uint16_t volume_flags;
}ntfs_volume;

typedef struct ntfs_dirent{
	uint64_t record;
	char name[FILE_NAME_MAX];
}ntfs_dirent;

typedef struct ntfs_directory{
	ntfs_dirent*entries;
	size_t count;
	size_t capacity;
	uint32_t*hash;
	size_t hash_capacity;
}ntfs_directory;

typedef struct ntfs_compression{
	uint32_t unit_size;
	uint64_t valid;
}ntfs_compression;

static inline int ntfs_u64_add(uint64_t left,uint64_t right,uint64_t*result){
	if(right>UINT64_MAX-left)return EOVERFLOW;
	*result=left+right;
	return 0;
}

static inline int ntfs_u64_mul(uint64_t left,uint64_t right,uint64_t*result){
	if(left&&right>UINT64_MAX/left)return EOVERFLOW;
	*result=left*right;
	return 0;
}

header_func ntfs_volume*ntfs_volume_of(optical_super*super){
	return super?super->private:NULL;
}

header_func uint16_t ntfs_le16(const void*data){
	return optical_le16(data);
}

header_func uint32_t ntfs_le32(const void*data){
	return optical_le32(data);
}

header_func uint64_t ntfs_le64(const void*data){
	return optical_le64(data);
}

header_func uint64_t ntfs_ref_record(const void*data){
	return (uint64_t)optical_le32(data)|((uint64_t)optical_le16((const uint8_t*)data+4)<<32);
}

extern void ntfs_attr_free(ntfs_attr*attr);
extern void ntfs_attrs_free(ntfs_attr*attrs,size_t count);
extern int ntfs_fixup(void*data,size_t bytes);
extern int ntfs_raw_read(optical_super*super,uint64_t offset,void*data,size_t length);
extern int ntfs_runs_read(optical_super*super,const ntfs_run*runs,size_t count,uint64_t offset,void*data,size_t length,size_t*done);
extern int ntfs_attr_segments(ntfs_volume*volume,optical_super*super,uint64_t record,const uint8_t*raw,uint32_t type,const uint16_t*name,size_t name_units,ntfs_attr**attrs,size_t*count);
extern int ntfs_attrs_data(optical_super*super,ntfs_attr*attrs,size_t count,uint8_t**data,size_t*size);
extern int ntfs_record_read(ntfs_volume*volume,optical_super*super,uint64_t record,uint8_t**raw);
extern int ntfs_load_record(optical_super*super,uint64_t record,optical_node**node);
extern int ntfs_load_entry(optical_node*directory,uint64_t record,optical_node**node);
extern int ntfs_load_metadata(optical_super*super,uint64_t record,ntfs_attr**attrs,size_t*count);
extern int ntfs_add_dirent(ntfs_directory*directory,uint64_t record,const char*name);
extern int ntfs_load_directory(optical_super*super,uint64_t record,optical_node*node);
extern int ntfs_next(optical_node*directory,uint64_t*cursor,optical_entry*entry);
extern bool ntfs_name_equal(optical_super*super,const char*left,const char*right);
extern int ntfs_load_upcase(optical_super*super);
extern int ntfs_compressed_init(optical_node*node);
extern int ntfs_compressed_read(optical_node*node,uint64_t offset,void*data,size_t length);
extern void ntfs_compressed_release(optical_node*node);
extern void ntfs_directory_release(optical_node*node);

#endif
