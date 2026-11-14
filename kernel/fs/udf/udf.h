/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* ECMA-167/UDF layouts, cross-checked with Linux fs/udf/ecma_167.h. */

#ifndef KERNEL_FS_UDF_UDF_H
#define KERNEL_FS_UDF_UDF_H

#include"../optical/optical.h"

typedef enum udf_descriptor_id{
	UDF_PRIMARY_VOLUME=1,
	UDF_ANCHOR=2,
	UDF_VOLUME_POINTER=3,
	UDF_PARTITION=5,
	UDF_LOGICAL_VOLUME=6,
	UDF_TERMINATOR=8,
	UDF_FILE_SET=256,
	UDF_FILE_IDENTIFIER=257,
	UDF_ALLOCATION_EXTENT=258,
	UDF_INDIRECT_ENTRY=259,
	UDF_FILE_ENTRY=261,
	UDF_EXTENDED_FILE_ENTRY=266,
}udf_descriptor_id;

typedef enum udf_allocation_type{
	UDF_AD_SHORT,
	UDF_AD_LONG,
	UDF_AD_EXTENDED,
	UDF_AD_INLINE,
}udf_allocation_type;

typedef enum udf_extent_type{
	UDF_EXTENT_RECORDED,
	UDF_EXTENT_UNRECORDED,
	UDF_EXTENT_UNALLOCATED,
	UDF_EXTENT_CONTINUATION,
}udf_extent_type;

typedef enum udf_file_type{
	UDF_DIRECTORY=4,
	UDF_REGULAR=5,
	UDF_SYMLINK=12,
}udf_file_type;

typedef enum udf_layout{
	UDF_TAG_SIZE=16,
	UDF_VRS_SECTOR=2048,
	UDF_ANCHOR_BLOCK=256,
	UDF_SEQUENCE_LIMIT=256,
	UDF_CHAIN_LIMIT=64,
	UDF_PARTITION_NUMBER=22,
	UDF_PARTITION_START=188,
	UDF_PARTITION_LENGTH=192,
	UDF_LOGICAL_LABEL=84,
	UDF_LOGICAL_BLOCK_SIZE=212,
	UDF_LOGICAL_CONTENTS=248,
	UDF_LOGICAL_MAP_LENGTH=264,
	UDF_LOGICAL_MAP_COUNT=268,
	UDF_LOGICAL_MAPS=440,
	UDF_FILE_SET_ROOT=400,
	UDF_FID_HEADER=38,
	UDF_FID_DIRECTORY=2,
	UDF_FID_DELETED=4,
	UDF_FID_PARENT=8,
}udf_layout;

typedef struct udf_tag{
	uint8_t identifier[2];
	uint8_t version[2];
	uint8_t checksum;
	uint8_t reserved;
	uint8_t serial[2];
	uint8_t crc[2];
	uint8_t crc_length[2];
	uint8_t location[4];
}udf_tag;

typedef struct udf_timestamp{
	uint8_t type[2];
	uint8_t year[2];
	uint8_t month,day,hour,minute,second;
	uint8_t centiseconds,hundreds,microseconds;
}udf_timestamp;

typedef struct udf_long_ad{
	uint8_t length[4];
	uint8_t block[4];
	uint8_t partition[2];
	uint8_t implementation[6];
}udf_long_ad;

typedef struct udf_icb{
	uint8_t prior[4];
	uint8_t strategy[2];
	uint8_t parameter[2];
	uint8_t entries[2];
	uint8_t reserved;
	uint8_t type;
	uint8_t parent_block[4];
	uint8_t parent_partition[2];
	uint8_t flags[2];
}udf_icb;

typedef struct udf_file_entry{
	udf_tag tag;
	udf_icb icb;
	uint8_t uid[4],gid[4],permissions[4],links[2];
	uint8_t format,display,record_length[4],information_length[8],recorded_blocks[8];
	udf_timestamp access,modify,change;
	uint8_t checkpoint[4];
	udf_long_ad extended_attributes;
	uint8_t implementation[32],unique[8],attribute_length[4],allocation_length[4];
	uint8_t data[];
}udf_file_entry;

typedef struct udf_extended_file_entry{
	udf_tag tag;
	udf_icb icb;
	uint8_t uid[4],gid[4],permissions[4],links[2];
	uint8_t format,display,record_length[4],information_length[8],object_size[8],recorded_blocks[8];
	udf_timestamp access,modify,birth,change;
	uint8_t checkpoint[4],reserved[4];
	udf_long_ad extended_attributes,stream;
	uint8_t implementation[32],unique[8],attribute_length[4],allocation_length[4];
	uint8_t data[];
}udf_extended_file_entry;

static_assert(sizeof(udf_tag)==16,"UDF descriptor tag layout");
static_assert(sizeof(udf_icb)==20,"UDF ICB layout");
static_assert(sizeof(udf_file_entry)==176,"UDF file entry layout");
static_assert(sizeof(udf_extended_file_entry)==216,"UDF extended file entry layout");

typedef struct udf_partition{
	uint16_t number;
	uint32_t sequence;
	uint32_t start;
	uint32_t blocks;
}udf_partition;

typedef struct udf_map{
	uint16_t partition;
}udf_map;

typedef struct udf_volume{
	udf_partition*partitions;
	size_t partition_count;
	udf_map*maps;
	size_t map_count;
}udf_volume;

header_func uint64_t udf_location(uint32_t block,uint16_t partition){
	return ((uint64_t)partition<<32)|block;
}

extern int udf_tag_check(const void*data,size_t length,uint32_t location,udf_descriptor_id expected);
extern int udf_decode(const uint8_t*data,size_t length,char*text,size_t capacity);
extern int64_t udf_time(const udf_timestamp*time);
extern int udf_partition_offset(optical_super*super,uint16_t partition,uint32_t block,uint64_t*offset);
extern int udf_read_descriptor(optical_super*super,uint64_t location,void*data,udf_descriptor_id expected);
extern int udf_load(optical_super*super,uint64_t location,optical_node**node);
extern int udf_next(optical_node*directory,uint64_t*cursor,optical_entry*entry);

#endif
