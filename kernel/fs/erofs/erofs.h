/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * EROFS, the read-only filesystem of Android's system, vendor and odm images
 * (on-disk format: Linux fs/erofs/erofs_fs.h). Read through the optical
 * read-only layer: flat and inline files, directories, symlinks, and
 * LZ4-compressed files with full or compact lcluster indexes.
 */

#ifndef KERNEL_FS_EROFS_EROFS_H
#define KERNEL_FS_EROFS_EROFS_H

#include"../optical/optical.h"
#include<kernel/task/sync.h>

#define EROFS_MAGIC 0xe0f5e1e2U
#define EROFS_SUPER_OFFSET 1024U
#define EROFS_SUPER_SIZE 128U
#define EROFS_SLOT_SIZE 32U
#define EROFS_NULL_ADDR 0xffffffffU
#define EROFS_NAME_LEN 255U
#define EROFS_DIRENT_SIZE 12U
#define EROFS_NID_MASK ((1ULL<<63)-1U)
/* Directories are read whole; keep a corrupt size from exhausting memory. */
#define EROFS_DIRECTORY_MAX (16U*1024U*1024U)
/* Largest decoded size of one physical cluster. */
#define EROFS_PCLUSTER_MAX_DSIZE (12U*1024U*1024U)

/* feature_incompat bits this driver reads. */
#define EROFS_INCOMPAT_LZ4_0PADDING 0x01U
#define EROFS_INCOMPAT_COMPR_CFGS 0x02U
/* Long xattr name prefixes only change xattrs, which are not read. */
#define EROFS_INCOMPAT_XATTR_PREFIXES 0x40U
#define EROFS_INCOMPAT_SUPPORTED (EROFS_INCOMPAT_LZ4_0PADDING|EROFS_INCOMPAT_COMPR_CFGS|EROFS_INCOMPAT_XATTR_PREFIXES)

typedef enum erofs_layout{
	EROFS_FLAT_PLAIN=0,
	EROFS_COMPRESSED_FULL=1,
	EROFS_FLAT_INLINE=2,
	EROFS_COMPRESSED_COMPACT=3,
	EROFS_CHUNK_BASED=4,
}erofs_layout;

typedef enum erofs_lcluster_type{
	EROFS_LCLUSTER_PLAIN=0,
	EROFS_LCLUSTER_HEAD1=1,
	EROFS_LCLUSTER_NONHEAD=2,
	EROFS_LCLUSTER_HEAD2=3,
}erofs_lcluster_type;

/* z_erofs_map_header h_advise bits. */
#define EROFS_ADVISE_COMPACTED_2B 0x0001U
#define EROFS_ADVISE_EXTENTS 0x0001U
#define EROFS_ADVISE_BIG_PCLUSTER_1 0x0002U
#define EROFS_ADVISE_BIG_PCLUSTER_2 0x0004U
#define EROFS_ADVISE_INLINE_PCLUSTER 0x0008U
#define EROFS_ADVISE_INTERLACED_PCLUSTER 0x0010U
#define EROFS_ADVISE_FRAGMENT_PCLUSTER 0x0020U
#define EROFS_LI_D0_CBLKCNT (1U<<11)
#define EROFS_COMPRESSION_LZ4 0U

typedef struct erofs_volume{
	uint32_t block_bits;
	uint32_t block_size;
	uint32_t directory_block_size;
	uint64_t meta_offset;
	int64_t epoch;
	uint32_t fixed_nsec;
	uint32_t incompat;
}erofs_volume;

/* State of one compressed file, kept on its node. */
typedef struct erofs_compressed{
	optical_super*super;
	uint64_t index_base;
	uint64_t total_blocks;
	uint16_t advise;
	uint8_t layout;
	uint8_t algorithms;
	uint8_t lcluster_bits;
	mutex lock;
	/* One metadata block holding the index entries last looked at. */
	uint8_t*meta;
	uint64_t meta_offset;
	bool meta_valid;
	/* One compressed block and the logical range it last decoded to. */
	uint8_t*input;
	uint8_t*output;
	size_t output_capacity;
	uint64_t output_start;
	size_t output_length;
}erofs_compressed;

header_func erofs_volume*erofs_volume_of(optical_super*super){
	return super->private;
}

extern int erofs_load(optical_super*super,uint64_t nid,optical_node**node);
extern int erofs_next(optical_node*directory,uint64_t*cursor,optical_entry*entry);
extern int erofs_compressed_init(optical_node*node,uint64_t inode_end,uint8_t layout);
extern int erofs_lz4_decompress(const uint8_t*input,size_t input_size,uint8_t*output,size_t capacity,size_t*produced);

#endif
