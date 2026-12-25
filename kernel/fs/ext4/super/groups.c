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

static void bitmap_set(uint8_t*bitmap,uint32_t bit){
	bitmap[bit>>3]|=(uint8_t)(1U<<(bit&7));
}

int ext_group_init_block_bitmap(ext_super*sb,uint32_t group){
	ext_group*g;
	uint8_t*bitmap;
	uint64_t first,table_blocks,block;
	uint32_t valid,bit;
	int r;
	if(unlikely(!sb||group>=sb->group_count))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	g=&sb->groups[group];
	log_debug("ext4: initialize block bitmap for group %u",group);
	first=(uint64_t)sb->first_data_block+(uint64_t)group*sb->blocks_per_group;
	valid=(uint32_t)MIN((uint64_t)sb->blocks_per_group,sb->blocks_count-first);
	if(unlikely(!(bitmap=zalloc(sb->block_size))))RET(ENOMEM);
	if(ext_group_has_super(sb,group)){
		uint32_t count=1U+sb->gdt_blocks+sb->reserved_gdt_blocks;
		for(bit=0;bit<count&&bit<valid;bit++)bitmap_set(bitmap,bit);
	}
	if(g->block_bitmap>=first&&g->block_bitmap<first+valid)
		bitmap_set(bitmap,(uint32_t)(g->block_bitmap-first));
	if(g->inode_bitmap>=first&&g->inode_bitmap<first+valid)
		bitmap_set(bitmap,(uint32_t)(g->inode_bitmap-first));
	table_blocks=((uint64_t)sb->inodes_per_group*sb->inode_size+
		sb->block_size-1)/sb->block_size;
	for(block=g->inode_table;block<g->inode_table+table_blocks;block++)
		if(block>=first&&block<first+valid)
			bitmap_set(bitmap,(uint32_t)(block-first));
	for(bit=valid;bit<sb->block_size*8U;bit++)bitmap_set(bitmap,bit);
	r=ext_block_write(sb,g->block_bitmap,bitmap);
	free(bitmap);
	if(r)RET(r);
	g->block_bitmap_dirty=true;
	g->flags&=(uint16_t)~EXT_BG_BLOCK_UNINIT;
	return ext_group_sync(sb,group);
}

int ext_group_init_inode_bitmap(ext_super*sb,uint32_t group){
	ext_group*g;
	uint8_t*bitmap;
	uint32_t valid,bit;
	int r;
	if(unlikely(!sb||group>=sb->group_count))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	g=&sb->groups[group];
	log_debug("ext4: initialize inode bitmap for group %u",group);
	valid=MIN(sb->inodes_per_group,sb->inode_count-group*sb->inodes_per_group);
	if(unlikely(!(bitmap=zalloc(sb->block_size))))RET(ENOMEM);
	for(bit=valid;bit<sb->block_size*8U;bit++)bitmap_set(bitmap,bit);
	r=ext_block_write(sb,g->inode_bitmap,bitmap);
	free(bitmap);
	if(r)RET(r);
	g->inode_bitmap_dirty=true;
	g->flags&=(uint16_t)~EXT_BG_INODE_UNINIT;
	g->itable_unused=valid;
	return ext_group_sync(sb,group);
}

static int ext_bitmap_csums(ext_super*sb,uint32_t group,uint8_t*raw,
bool block,bool inode){
	ext_group*g=&sb->groups[group];
	uint8_t*bitmap;
	uint32_t csum;
	int r;
	if(!(sb->ro_compat&EXT_RO_METADATA_CSUM))return 0;
	if(unlikely(!(bitmap=malloc(sb->block_size))))RET(ENOMEM);
	if(block)r=ext_block_read(sb,g->block_bitmap,bitmap);
	else r=0;
	if(block&&!r){
		csum=ext_crc32c(sb->csum_seed,bitmap,sb->blocks_per_group/8U);
		ext_put_le16(raw+24,(uint16_t)csum);
		if(sb->desc_size>=58)ext_put_le16(raw+56,(uint16_t)(csum>>16));
	}
	if(inode&&!r)r=ext_block_read(sb,g->inode_bitmap,bitmap);
	if(inode&&!r){
		csum=ext_crc32c(sb->csum_seed,bitmap,sb->inodes_per_group/8U);
		ext_put_le16(raw+26,(uint16_t)csum);
		if(sb->desc_size>=60)ext_put_le16(raw+58,(uint16_t)(csum>>16));
	}
	free(bitmap);
	return r;
}

int ext_group_verify_bitmap(ext_super*sb,uint32_t group,bool block,
const uint8_t*bitmap){
	ext_group*g;
	uint32_t expected,length,csum;
	if(unlikely(!sb||!bitmap||group>=sb->group_count))RET(EINVAL);
	if(!(sb->ro_compat&EXT_RO_METADATA_CSUM))return 0;
	g=&sb->groups[group];
	expected=block?g->block_bitmap_csum:g->inode_bitmap_csum;
	length=block?sb->blocks_per_group/8U:sb->inodes_per_group/8U;
	if(unlikely(!length))RET(EIO);
	csum=ext_crc32c(sb->csum_seed,bitmap,length);
	if(block?sb->desc_size<58:sb->desc_size<60)csum&=0xffffU;
	if(unlikely(csum!=expected)){
		log_error("ext4: group %u %s bitmap checksum mismatch",group,
			block?"block":"inode");
		sb->read_only=true;
		RET(EIO);
	}
	return 0;
}

int ext_group_sync(ext_super*sb,uint32_t group){
	uint8_t*block,*raw;
	uint64_t off;
	uint32_t inside;
	ext_group*g;
	int r;
	if(unlikely(!sb||group>=sb->group_count))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	g=&sb->groups[group];
	if(unlikely(!(block=malloc(sb->block_size))))RET(ENOMEM);
	off=ext_desc_offset(sb,group);
	inside=(uint32_t)(off%sb->block_size);
	raw=block+inside;
	r=ext_block_read(sb,off/sb->block_size,block);
	if(!r){
		ext_put_le16(raw+12,(uint16_t)g->free_blocks);
		ext_put_le16(raw+14,(uint16_t)g->free_inodes);
		ext_put_le16(raw+16,(uint16_t)g->used_dirs);
		ext_put_le16(raw+18,g->flags);
		ext_put_le16(raw+28,(uint16_t)g->itable_unused);
		if(sb->has_64bit&&sb->desc_size>=64){
			ext_put_le16(raw+44,(uint16_t)(g->free_blocks>>16));
			ext_put_le16(raw+46,(uint16_t)(g->free_inodes>>16));
			ext_put_le16(raw+48,(uint16_t)(g->used_dirs>>16));
			ext_put_le16(raw+50,(uint16_t)(g->itable_unused>>16));
		}
		if(unlikely((r=ext_bitmap_csums(sb,group,raw,
			g->block_bitmap_dirty,g->inode_bitmap_dirty))!=0))goto out;
		g->block_bitmap_dirty=false;
		g->inode_bitmap_dirty=false;
		g->block_bitmap_csum=ext_get_le16(raw+24);
		g->inode_bitmap_csum=ext_get_le16(raw+26);
		if(sb->desc_size>=58)
			g->block_bitmap_csum|=(uint32_t)ext_get_le16(raw+56)<<16;
		if(sb->desc_size>=60)
			g->inode_bitmap_csum|=(uint32_t)ext_get_le16(raw+58)<<16;
		if(sb->ro_compat&(EXT_RO_GDT_CSUM|EXT_RO_METADATA_CSUM))
			ext_put_le16(raw+30,ext_group_csum(sb,group,raw));
		r=ext_block_write(sb,off/sb->block_size,block);
	}
out:
	free(block);
	if(r&&!ext_txn_can_undo(sb,r))sb->read_only=true;
	return r;
}

/* What allocation changes in a descriptor; where its tables lie stays as mounted. */
static void ext_group_load_counts(ext_super*sb,ext_group*x,const uint8_t*raw){
	x->free_blocks=ext_get_le16(raw+12);
	x->free_inodes=ext_get_le16(raw+14);
	x->used_dirs=ext_get_le16(raw+16);
	x->itable_unused=ext_get_le16(raw+28);
	x->flags=ext_get_le16(raw+18);
	x->block_bitmap_csum=ext_get_le16(raw+24);
	x->inode_bitmap_csum=ext_get_le16(raw+26);
	if(sb->has_64bit&&sb->desc_size>=64){
		x->free_blocks|=(uint32_t)ext_get_le16(raw+44)<<16;
		x->free_inodes|=(uint32_t)ext_get_le16(raw+46)<<16;
		x->used_dirs|=(uint32_t)ext_get_le16(raw+48)<<16;
		x->itable_unused|=(uint32_t)ext_get_le16(raw+50)<<16;
	}
	if(sb->desc_size>=58)
		x->block_bitmap_csum|=(uint32_t)ext_get_le16(raw+56)<<16;
	if(sb->desc_size>=60)
		x->inode_bitmap_csum|=(uint32_t)ext_get_le16(raw+58)<<16;
}

int ext_groups_reload(ext_super*sb){
	uint8_t*raw=malloc(sb->desc_size);
	int r=0;
	if(unlikely(!raw))RET(ENOMEM);
	for(uint32_t g=0;g<sb->group_count;g++){
		if((r=ext_meta_read(sb,ext_desc_offset(sb,g),raw,sb->desc_size)))break;
		ext_group_load_counts(sb,&sb->groups[g],raw);
		sb->groups[g].block_bitmap_dirty=sb->groups[g].inode_bitmap_dirty=false;
	}
	free(raw);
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
		ext_group_load_counts(sb,x,raw);
		if(sb->has_64bit&&sb->desc_size>=64){
			x->block_bitmap|=(uint64_t)ext_get_le32(raw+32)<<32;
			x->inode_bitmap|=(uint64_t)ext_get_le32(raw+36)<<32;
			x->inode_table|=(uint64_t)ext_get_le32(raw+40)<<32;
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
		if((sb->ro_compat&(EXT_RO_GDT_CSUM|EXT_RO_METADATA_CSUM))&&
			ext_get_le16(raw+30)!=ext_group_csum(sb,g,raw)){
			r=EIO;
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
		if(unlikely(x->free_blocks>limit-first||x->free_inodes>valid_inodes||
			x->used_dirs>valid_inodes||x->itable_unused>valid_inodes)){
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
		if(!sb->read_only&&!sb->recovering)r=EIO;
		else sb->free_blocks=total_free_blocks,sb->free_inodes=(uint32_t)total_free_inodes;
	}
	return r;
}
