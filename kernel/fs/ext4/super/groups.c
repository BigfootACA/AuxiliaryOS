/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ext group descriptor validation and updates.
 */

#include"../ext4.h"

static uint64_t ext_desc_offset(ext_super*sb,uint32_t group){
	return (uint64_t)(sb->first_data_block+1)*sb->block_size+(uint64_t)group*sb->desc_size;
}

int ext_group_sync(ext_super*sb,uint32_t group){
	uint8_t*raw;
	ext_group*g;
	int r;
	if(unlikely(!sb||group>=sb->group_count))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	g=&sb->groups[group];
	if(unlikely(!(raw=malloc(sb->desc_size))))RET(ENOMEM);
	r=ext_meta_read(sb,ext_desc_offset(sb,group),raw,sb->desc_size);
	if(!r){
		ext_put_le16(raw+12,(uint16_t)g->free_blocks);
		ext_put_le16(raw+14,(uint16_t)g->free_inodes);
		ext_put_le16(raw+16,(uint16_t)g->used_dirs);
		if(sb->has_64bit&&sb->desc_size>=64){
			ext_put_le16(raw+44,(uint16_t)(g->free_blocks>>16));
			ext_put_le16(raw+46,(uint16_t)(g->free_inodes>>16));
			ext_put_le16(raw+48,(uint16_t)(g->used_dirs>>16));
		}
		r=ext_meta_write(sb,ext_desc_offset(sb,group),raw,sb->desc_size);
	}
	free(raw);
	if(r)sb->read_only=true;
	return r;
}

int ext_read_groups(ext_super*sb){
	uint8_t*raw;
	uint64_t table_blocks,limit,first,metadata_end;
	uint64_t total_free_blocks=0,total_free_inodes=0;
	uint32_t g,valid_inodes,table_first_group,table_last_group;
	int r=0;
	if(unlikely((size_t)sb->group_count>SIZE_MAX/sizeof(*sb->groups)))RET(EOVERFLOW);
	if(unlikely(!(sb->groups=zalloc((size_t)sb->group_count*sizeof(*sb->groups)))))RET(ENOMEM);
	if(unlikely(!(raw=malloc(sb->desc_size))))RET(ENOMEM);
	table_blocks=((uint64_t)sb->inodes_per_group*sb->inode_size+sb->block_size-1)/sb->block_size;
	for(g=0;g<sb->group_count;g++){
		ext_group*x=&sb->groups[g];
		r=ext_meta_read(sb,ext_desc_offset(sb,g),raw,sb->desc_size);
		if(r)break;
		x->block_bitmap=ext_get_le32(raw);
		x->inode_bitmap=ext_get_le32(raw+4);
		x->inode_table=ext_get_le32(raw+8);
		x->free_blocks=ext_get_le16(raw+12);
		x->free_inodes=ext_get_le16(raw+14);
		x->used_dirs=ext_get_le16(raw+16);
		if(sb->has_64bit&&sb->desc_size>=64){
			x->block_bitmap|=(uint64_t)ext_get_le32(raw+32)<<32;
			x->inode_bitmap|=(uint64_t)ext_get_le32(raw+36)<<32;
			x->inode_table|=(uint64_t)ext_get_le32(raw+40)<<32;
			x->free_blocks|=(uint32_t)ext_get_le16(raw+44)<<16;
			x->free_inodes|=(uint32_t)ext_get_le16(raw+46)<<16;
			x->used_dirs|=(uint32_t)ext_get_le16(raw+48)<<16;
		}
		limit=sb->blocks_count;
		if(
			unlikely(
				!x->block_bitmap||x->block_bitmap>=limit||!x->inode_bitmap||x->inode_bitmap>=limit||
				!x->inode_table||x->inode_table>=limit||table_blocks>limit-x->inode_table
			)
		){
			r=EINVAL;
			break;
		}
		if(
			unlikely(
				x->block_bitmap==x->inode_bitmap||
				(x->block_bitmap>=x->inode_table&&x->block_bitmap-x->inode_table<table_blocks)||
				(x->inode_bitmap>=x->inode_table&&x->inode_bitmap-x->inode_table<table_blocks)
			)
		){
			r=EINVAL;
			break;
		}
		if(
			unlikely(
				ext_fixed_metadata_block(sb,x->block_bitmap)||ext_fixed_metadata_block(sb,x->inode_bitmap)||
				ext_fixed_metadata_block(sb,x->inode_table)||ext_fixed_metadata_block(sb,x->inode_table+table_blocks-1)
			)
		){
			r=EINVAL;
			break;
		}
		table_first_group=(uint32_t)((x->inode_table-sb->first_data_block)/sb->blocks_per_group);
		table_last_group=(uint32_t)((x->inode_table+table_blocks-1-sb->first_data_block)/sb->blocks_per_group);
		if(unlikely(table_first_group!=table_last_group&&ext_group_has_super(sb,table_last_group))){
			r=EINVAL;
			break;
		}
		first=(uint64_t)sb->first_data_block+(uint64_t)g*sb->blocks_per_group;
		limit=MIN(sb->blocks_count,first+sb->blocks_per_group);
		valid_inodes=MIN(sb->inodes_per_group,sb->inode_count-g*sb->inodes_per_group);
		if(unlikely(x->free_blocks>limit-first||x->free_inodes>valid_inodes||x->used_dirs>valid_inodes)){
			r=EINVAL;
			break;
		}
		total_free_blocks+=x->free_blocks,total_free_inodes+=x->free_inodes;
		if(!(sb->incompat&EXT_INCOMPAT_FLEX_BG)){
			if(
				unlikely(
					x->block_bitmap<first||x->block_bitmap>=limit||x->inode_bitmap<first||
					x->inode_bitmap>=limit||x->inode_table<first||table_blocks>limit-x->inode_table
				)
			){
				r=EINVAL;
				break;
			}
			if(ext_group_has_super(sb,g)){
				metadata_end=first+1+sb->gdt_blocks+sb->reserved_gdt_blocks;
				if(unlikely(x->block_bitmap<metadata_end||x->inode_bitmap<metadata_end||x->inode_table<metadata_end)){
					r=EINVAL;
					break;
				}
			}
		}
	}
	free(raw);
	if(!r&&unlikely(total_free_blocks!=sb->free_blocks||total_free_inodes!=sb->free_inodes)){
		if(!sb->read_only)r=EINVAL;
		else sb->free_blocks=total_free_blocks,sb->free_inodes=(uint32_t)total_free_inodes;
	}
	return r;
}
