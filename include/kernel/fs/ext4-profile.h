/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FS_EXT4_PROFILE_H
#define KERNEL_FS_EXT4_PROFILE_H

#include<stdint.h>
#include<stdbool.h>

#define EXT4_PROFILE_COMPAT_HAS_JOURNAL  0x0004U
#define EXT4_PROFILE_COMPAT_EXT_ATTR     0x0008U
#define EXT4_PROFILE_COMPAT_RESIZE_INODE 0x0010U
#define EXT4_PROFILE_COMPAT_DIR_INDEX    0x0020U

#define EXT4_PROFILE_INCOMPAT_FILETYPE   0x0002U
#define EXT4_PROFILE_INCOMPAT_EXTENTS    0x0040U
#define EXT4_PROFILE_INCOMPAT_64BIT      0x0080U
#define EXT4_PROFILE_INCOMPAT_FLEX_BG    0x0200U

#define EXT4_PROFILE_RO_SPARSE_SUPER     0x0001U
#define EXT4_PROFILE_RO_LARGE_FILE       0x0002U
#define EXT4_PROFILE_RO_HUGE_FILE        0x0008U
#define EXT4_PROFILE_RO_DIR_NLINK        0x0020U
#define EXT4_PROFILE_RO_EXTRA_ISIZE      0x0040U
#define EXT4_PROFILE_RO_METADATA_CSUM    0x0400U
#define EXT4_PROFILE_RO_GDT_CSUM         0x0010U
#define EXT4_PROFILE_RO_QUOTA            0x0100U

#define EXT4_PROFILE_INSTALL_COMPAT \
	(EXT4_PROFILE_COMPAT_HAS_JOURNAL|EXT4_PROFILE_COMPAT_RESIZE_INODE|\
	EXT4_PROFILE_COMPAT_DIR_INDEX)
#define EXT4_PROFILE_INSTALL_INCOMPAT \
	(EXT4_PROFILE_INCOMPAT_FILETYPE|EXT4_PROFILE_INCOMPAT_EXTENTS|\
	EXT4_PROFILE_INCOMPAT_64BIT|EXT4_PROFILE_INCOMPAT_FLEX_BG)
#define EXT4_PROFILE_INSTALL_RO_COMPAT \
	(EXT4_PROFILE_RO_SPARSE_SUPER|EXT4_PROFILE_RO_LARGE_FILE|\
	EXT4_PROFILE_RO_HUGE_FILE|EXT4_PROFILE_RO_DIR_NLINK|\
	EXT4_PROFILE_RO_EXTRA_ISIZE|EXT4_PROFILE_RO_METADATA_CSUM)

#define EXT4_PROFILE_ANDROID_COMPAT \
	(EXT4_PROFILE_COMPAT_EXT_ATTR|EXT4_PROFILE_COMPAT_HAS_JOURNAL|\
	EXT4_PROFILE_COMPAT_DIR_INDEX)
#define EXT4_PROFILE_ANDROID_INCOMPAT \
	(EXT4_PROFILE_INCOMPAT_FILETYPE|EXT4_PROFILE_INCOMPAT_EXTENTS)
#define EXT4_PROFILE_ANDROID_RO_COMPAT \
	(EXT4_PROFILE_RO_SPARSE_SUPER|EXT4_PROFILE_RO_LARGE_FILE|\
	EXT4_PROFILE_RO_HUGE_FILE|EXT4_PROFILE_RO_DIR_NLINK|\
	EXT4_PROFILE_RO_EXTRA_ISIZE|EXT4_PROFILE_RO_GDT_CSUM|\
	EXT4_PROFILE_RO_QUOTA)

#define EXT4_PROFILE_RESIZE_MAX_FACTOR 1024ULL
#define EXT4_PROFILE_RESIZE_MAX_BLOCKS 0xffffffffULL

/* The one feature set accepted for writable automatic-install volumes. */
typedef struct ext4_write_profile{
	const char*name;
	uint32_t compat;
	uint32_t incompat;
	uint32_t ro_compat;
	const char*mount_options;
}ext4_write_profile;

typedef enum ext4_android_profile_kind{
	EXT4_ANDROID_STOCK=0,
	EXT4_ANDROID_METADATA_CSUM=1,
}ext4_android_profile_kind;

extern const ext4_write_profile*ext4_install_profile(void);
extern const ext4_write_profile*ext4_android_profile(ext4_android_profile_kind kind);
extern bool ext4_write_profile_matches(const ext4_write_profile*profile,
	uint32_t compat,uint32_t incompat,uint32_t ro_compat);

/* Match mke2fs's default online-resize reservation for an existing image. */
static inline uint16_t ext4_profile_reserved_gdt_blocks(
uint32_t block_size,uint32_t desc_size,uint32_t blocks_per_group,
uint32_t first_data_block,uint64_t blocks_count){
	uint64_t max_blocks=EXT4_PROFILE_RESIZE_MAX_BLOCKS;
	uint64_t groups,rsv_groups,desc_blocks,gdt_per_block,reserved,capacity;
	if(!block_size||!desc_size||desc_size>block_size||!blocks_per_group||
		blocks_count<=first_data_block)return 0;
	if(blocks_count>EXT4_PROFILE_RESIZE_MAX_BLOCKS)return 0;
	if(blocks_count<max_blocks/EXT4_PROFILE_RESIZE_MAX_FACTOR)
		max_blocks=blocks_count*EXT4_PROFILE_RESIZE_MAX_FACTOR;
	groups=(blocks_count-first_data_block+blocks_per_group-1)/blocks_per_group;
	if(groups>(UINT64_MAX-(block_size-1))/desc_size)return 0;
	desc_blocks=(groups*desc_size+block_size-1)/block_size;
	rsv_groups=(max_blocks-first_data_block+blocks_per_group-1)/blocks_per_group;
	gdt_per_block=block_size/desc_size;
	if(rsv_groups>UINT64_MAX-(gdt_per_block-1))return 0;
	reserved=(rsv_groups+gdt_per_block-1)/gdt_per_block;
	if(reserved<=desc_blocks)return 0;
	reserved-=desc_blocks;
	capacity=block_size/4U;
	if(reserved>capacity)reserved=capacity;
	if(reserved>UINT16_MAX)reserved=UINT16_MAX;
	return (uint16_t)reserved;
}

#endif
