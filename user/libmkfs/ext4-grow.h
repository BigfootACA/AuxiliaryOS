/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef LIBMKFS_EXT4_GROW_H
#define LIBMKFS_EXT4_GROW_H

#include"internal.h"

typedef struct ext4_grow_geometry{
	uint8_t superblock[1024];
	uint64_t old_blocks,new_blocks;
	uint32_t blocks_per_group,inodes_per_group;
	uint32_t old_groups,new_groups,old_desc_blocks,new_desc_blocks;
	uint16_t inode_size,desc_size,reserved_gdt;
	uint32_t compat,incompat,ro_compat;
}ext4_grow_geometry;

typedef struct ext4_grow_group{
	uint64_t first,superblock,descriptors,block_bitmap,inode_bitmap,inode_table;
	uint32_t blocks,descriptor_blocks,inode_table_blocks;
}ext4_grow_group;

extern int mkfs_ext4_growth_geometry(mkfs_disk*disk,ext4_grow_geometry*geometry);
extern int mkfs_ext4_growth_invalidate(mkfs_disk*disk,
	const ext4_grow_geometry*geometry);
extern bool mkfs_ext4_growth_has_super(const ext4_grow_geometry*geometry,uint32_t group);
extern int mkfs_ext4_growth_group(const ext4_grow_geometry*geometry,uint32_t group,
	ext4_grow_group*layout);
extern int mkfs_ext4_growth_read_descriptors(mkfs_disk*disk,
	const ext4_grow_geometry*geometry,uint8_t**descriptors);
extern int mkfs_ext4_growth_extend_last(mkfs_disk*disk,const ext4_grow_geometry*geometry,
	uint8_t*descriptors,uint32_t*added_blocks,bool write_changes);
extern int mkfs_ext4_growth_init_group(mkfs_disk*disk,const ext4_grow_geometry*geometry,
	uint32_t group,uint8_t*descriptor);
extern int mkfs_ext4_growth_publish(mkfs_disk*disk,const ext4_grow_geometry*geometry,
	const uint8_t*descriptors,const uint8_t*superblock);
extern int mkfs_ext4_growth_resize_inode(mkfs_disk*disk,const ext4_grow_geometry*geometry,
	const uint8_t*descriptors,bool write_changes);
extern int mkfs_ext4_grow(mkfs_disk*disk);

#endif
