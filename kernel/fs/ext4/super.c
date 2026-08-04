/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ext superblock, group descriptors, inode table and allocation bitmaps.
 */

#include"ext4.h"

static int ext_raw_io(ext_super*sb,uint64_t off,void*data,size_t len,bool write){
	uint64_t bytes,base;
	size_t done=0,inside,chunk;
	unsigned block;
	uint8_t*bounce;
	int r=0;
	if(unlikely(!sb||!sb->disk||(!data&&len)))RET(EINVAL);
	if(!len)return 0;
	if(unlikely(sb->disk->capacity>UINT64_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
	bytes=sb->disk->capacity*BLOCK_SECTOR_SIZE;
	if(unlikely(off>bytes||len>bytes-off))RET(EIO);
	block=sb->disk->logical_block_size?:BLOCK_SECTOR_SIZE;
	if(unlikely(block<BLOCK_SECTOR_SIZE||block%BLOCK_SECTOR_SIZE))RET(EINVAL);
	if(unlikely(!(bounce=malloc(block))))RET(ENOMEM);
	while(done<len){
		base=((off+done)/block)*block;
		inside=(size_t)(off+done-base);
		chunk=MIN(len-done,(size_t)block-inside);
		if(!inside&&chunk==block){
			r=write?blk_write(sb->disk,base/BLOCK_SECTOR_SIZE,
				(uint8_t*)data+done,block):
				blk_read(sb->disk,base/BLOCK_SECTOR_SIZE,
				(uint8_t*)data+done,block);
		}else{
			r=blk_read(sb->disk,base/BLOCK_SECTOR_SIZE,bounce,block);
			if(!r&&write){
				memcpy(bounce+inside,(uint8_t*)data+done,chunk);
				r=blk_write(sb->disk,base/BLOCK_SECTOR_SIZE,bounce,block);
			}else if(!r)memcpy((uint8_t*)data+done,bounce+inside,chunk);
		}
		if(unlikely(r))break;
		done+=chunk;
	}
	free(bounce);
	return r;
}

int ext_raw_read(ext_super*sb,uint64_t off,void*data,size_t len){
	return ext_raw_io(sb,off,data,len,false);
}

int ext_raw_write(ext_super*sb,uint64_t off,const void*data,size_t len){
	if(unlikely(sb&&sb->read_only))RET(EROFS);
	return ext_raw_io(sb,off,(void*)data,len,true);
}

int ext_block_read(ext_super*sb,uint64_t block,void*data){
	if(unlikely(!sb||block>=sb->blocks_count))RET(EIO);
	if(unlikely(block>UINT64_MAX/sb->block_size))RET(EOVERFLOW);
	return ext_raw_read(sb,block*sb->block_size,data,sb->block_size);
}

int ext_block_write(ext_super*sb,uint64_t block,const void*data){
	if(unlikely(!sb||block>=sb->blocks_count))RET(EIO);
	if(unlikely(block>UINT64_MAX/sb->block_size))RET(EOVERFLOW);
	return ext_raw_write(sb,block*sb->block_size,data,sb->block_size);
}

int ext_super_sync(ext_super*sb,bool clean){
	uint16_t state;
	int r;
	if(unlikely(!sb))RET(EINVAL);
	if(sb->read_only)return 0;
	ext_put_le32(sb->raw_super+12,(uint32_t)sb->free_blocks);
	ext_put_le32(sb->raw_super+16,sb->free_inodes);
	if(sb->has_64bit)ext_put_le32(sb->raw_super+344,(uint32_t)(sb->free_blocks>>32));
	state=ext_get_le16(sb->raw_super+58);
	if(clean&&!sb->mounted_dirty)state|=EXT_VALID_FS;
	else state&=(uint16_t)~EXT_VALID_FS;
	ext_put_le16(sb->raw_super+58,state);
	r=ext_raw_write(sb,1024,sb->raw_super,sizeof(sb->raw_super));
	if(r)sb->read_only=true;
	return r;
}

static uint64_t ext_desc_offset(ext_super*sb,uint32_t group){
	return (uint64_t)(sb->first_data_block+1)*sb->block_size+
		(uint64_t)group*sb->desc_size;
}

int ext_group_sync(ext_super*sb,uint32_t group){
	uint8_t*raw;
	ext_group*g;
	int r;
	if(unlikely(!sb||group>=sb->group_count))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	g=&sb->groups[group];
	if(unlikely(!(raw=malloc(sb->desc_size))))RET(ENOMEM);
	r=ext_raw_read(sb,ext_desc_offset(sb,group),raw,sb->desc_size);
	if(!r){
		ext_put_le16(raw+12,(uint16_t)g->free_blocks);
		ext_put_le16(raw+14,(uint16_t)g->free_inodes);
		ext_put_le16(raw+16,(uint16_t)g->used_dirs);
		if(sb->has_64bit&&sb->desc_size>=64){
			ext_put_le16(raw+44,(uint16_t)(g->free_blocks>>16));
			ext_put_le16(raw+46,(uint16_t)(g->free_inodes>>16));
			ext_put_le16(raw+48,(uint16_t)(g->used_dirs>>16));
		}
		r=ext_raw_write(sb,ext_desc_offset(sb,group),raw,sb->desc_size);
	}
	free(raw);
	if(r)sb->read_only=true;
	return r;
}

static int ext_inode_location(ext_super*sb,uint32_t ino,uint64_t*off,
	uint32_t*group_out,uint32_t*index_out){
	uint32_t group,index;
	uint64_t base,delta;
	if(unlikely(!sb||!ino||ino>sb->inode_count))RET(EINVAL);
	group=(ino-1)/sb->inodes_per_group;
	index=(ino-1)%sb->inodes_per_group;
	if(unlikely(group>=sb->group_count))RET(EIO);
	base=sb->groups[group].inode_table;
	if(unlikely(base>=sb->blocks_count))RET(EIO);
	delta=(uint64_t)index*sb->inode_size;
	if(unlikely(base>UINT64_MAX/sb->block_size||
		delta>UINT64_MAX-base*sb->block_size))RET(EOVERFLOW);
	*off=base*sb->block_size+delta;
	if(group_out)*group_out=group;
	if(index_out)*index_out=index;
	return 0;
}

int ext_inode_read(ext_super*sb,uint32_t ino,ext_node*node){
	uint8_t*raw;
	uint64_t off,blocks;
	unsigned i;
	int r;
	if(unlikely(!node))RET(EINVAL);
	if(unlikely((r=ext_inode_location(sb,ino,&off,NULL,NULL))!=0))RET(r);
	if(unlikely(!(raw=malloc(sb->inode_size))))RET(ENOMEM);
	r=ext_raw_read(sb,off,raw,sb->inode_size);
	if(r)goto out;
	memzero(node,sizeof(*node));
	node->sb=sb,node->ino=ino;
	node->mode=ext_get_le16(raw);
	node->size=ext_get_le32(raw+4);
	if(S_ISREG(node->mode))node->size|=(uint64_t)ext_get_le32(raw+108)<<32;
	node->map_blocks=(node->size+sb->block_size-1)/sb->block_size;
	node->links=ext_get_le16(raw+26);
	blocks=ext_get_le32(raw+28);
	if(sb->ro_compat&EXT_RO_HUGE_FILE)
		blocks|=(uint64_t)ext_get_le16(raw+116)<<32;
	node->flags=ext_get_le32(raw+32);
	if(unlikely((node->flags&EXT_HUGE_FILE_FL)&&
		!(sb->ro_compat&EXT_RO_HUGE_FILE))){r=EIO;goto out;}
	if(node->flags&EXT_HUGE_FILE_FL)blocks*=sb->block_size/512U;
	node->sectors=blocks;
	node->file_acl=ext_get_le32(raw+104);
	if(sb->has_64bit&&sb->inode_size>=128)
		node->file_acl|=(uint64_t)ext_get_le16(raw+118)<<32;
	for(i=0;i<EXT_N_BLOCKS;i++)node->block[i]=ext_get_le32(raw+40+i*4);
	if(unlikely(!node->mode||(!S_ISREG(node->mode)&&!S_ISDIR(node->mode)&&
		!S_ISLNK(node->mode))))r=ENOTSUP;
	if(unlikely(node->flags&(EXT_INLINE_DATA_FL|EXT_ENCRYPT_FL)))r=ENOTSUP;
out:
	free(raw);
	return r;
}

int ext_inode_sync(ext_node*node){
	ext_super*sb=node?node->sb:NULL;
	uint8_t*raw;
	uint64_t off,blocks;
	unsigned i;
	int r;
	if(unlikely(!sb||!node->ino))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	if(unlikely((r=ext_inode_location(sb,node->ino,&off,NULL,NULL))!=0))RET(r);
	if(unlikely(!(raw=malloc(sb->inode_size))))RET(ENOMEM);
	r=ext_raw_read(sb,off,raw,sb->inode_size);
	if(r)goto out;
	ext_put_le16(raw,node->mode);
	ext_put_le32(raw+4,(uint32_t)node->size);
	ext_put_le16(raw+26,node->links);
	blocks=node->sectors;
	if(node->flags&EXT_HUGE_FILE_FL)blocks/=sb->block_size/512U;
	if(unlikely(!(sb->ro_compat&EXT_RO_HUGE_FILE)&&blocks>UINT32_MAX)){
		r=EFBIG;goto out;
	}
	ext_put_le32(raw+28,(uint32_t)blocks);
	ext_put_le32(raw+32,node->flags);
	for(i=0;i<EXT_N_BLOCKS;i++)ext_put_le32(raw+40+i*4,node->block[i]);
	ext_put_le32(raw+104,(uint32_t)node->file_acl);
	if(S_ISREG(node->mode))ext_put_le32(raw+108,(uint32_t)(node->size>>32));
	if(sb->ro_compat&EXT_RO_HUGE_FILE)
		ext_put_le16(raw+116,(uint16_t)(blocks>>32));
	if(sb->has_64bit)ext_put_le16(raw+118,(uint16_t)(node->file_acl>>32));
	r=ext_raw_write(sb,off,raw,sb->inode_size);
out:
	free(raw);
	if(r)sb->read_only=true;
	return r;
}

ext_node*ext_node_ref(ext_node*node){
	if(node)node->refs++;
	return node;
}

ext_node*ext_node_get(ext_super*sb,uint32_t ino,uint32_t parent,const char*name){
	ext_node*n;
	for(n=sb?sb->nodes:NULL;n;n=n->next)if(n->ino==ino){
		ext_node_ref(n);
		if(parent)n->parent_ino=parent;
		if(name&&name[0])strlcpy(n->name,name,sizeof(n->name));
		return n;
	}
	if(unlikely(!sb||!(n=zalloc(sizeof(*n)))))return NULL;
	if(unlikely(ext_inode_read(sb,ino,n)!=0)){free(n);return NULL;}
	n->refs=1,n->parent_ino=parent;
	if(name)strlcpy(n->name,name,sizeof(n->name));
	n->next=sb->nodes,sb->nodes=n;
	return n;
}

void ext_attach(file*fo,ext_node*node){
	if(!fo||!node)return;
	fo->userdata=ext_node_ref(node);
	fo->type=ext_node_is_dir(node)?FILE_FOLDER:
		ext_node_is_symlink(node)?FILE_SYMLINK:FILE_NORMAL;
	fo->ino=node->ino;
	fo->mode=node->mode&07777;
}

static void ext_node_unlist(ext_node*node){
	ext_node**p;
	if(!node||!node->sb)return;
	for(p=&node->sb->nodes;*p;p=&(*p)->next)if(*p==node){
		*p=node->next;
		return;
	}
}

void ext_node_unref_locked(ext_node*node){
	if(!node||!node->refs)return;
	if(--node->refs)return;
	if(node->unlinked&&ext_inode_release(node)!=0)node->sb->read_only=true;
	ext_node_unlist(node);
	free(node);
}

static int ext_bitmap_write_bit(ext_super*sb,uint64_t bitmap,uint32_t bit,bool set){
	uint8_t*raw;
	int r;
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	r=ext_block_read(sb,bitmap,raw);
	if(!r){
		if(set)raw[bit>>3]|=(uint8_t)(1U<<(bit&7));
		else raw[bit>>3]&=(uint8_t)~(1U<<(bit&7));
		r=ext_block_write(sb,bitmap,raw);
	}
	free(raw);
	return r;
}

int ext_inode_alloc(ext_super*sb,uint16_t mode,uint32_t parent,
	const char*name,ext_node**out){
	uint8_t*bitmap,*zero;
	uint32_t g,bit,valid,ino;
	uint64_t off;
	ext_node*n=NULL;
	int r=ENOSPC;
	if(unlikely(!sb||!out||sb->read_only))RET(sb&&sb->read_only?EROFS:EINVAL);
	*out=NULL;
	if(unlikely(!(bitmap=malloc(sb->block_size))))RET(ENOMEM);
	for(g=0;g<sb->group_count;g++){
		if(!sb->groups[g].free_inodes)continue;
		if(unlikely((r=ext_block_read(sb,sb->groups[g].inode_bitmap,bitmap))!=0))goto done;
		valid=MIN(sb->inodes_per_group,sb->inode_count-g*sb->inodes_per_group);
		for(bit=0;bit<valid;bit++){
			ino=g*sb->inodes_per_group+bit+1;
			if(ino<sb->first_ino)continue;
			if(bitmap[bit>>3]&(1U<<(bit&7)))continue;
			bitmap[bit>>3]|=(uint8_t)(1U<<(bit&7));
			r=ext_block_write(sb,sb->groups[g].inode_bitmap,bitmap);
			if(r)goto done;
			if(unlikely(!(zero=zalloc(sb->inode_size)))){r=ENOMEM;goto rollback_bit;}
			r=ext_inode_location(sb,ino,&off,NULL,NULL);
			if(!r)r=ext_raw_write(sb,off,zero,sb->inode_size);
			free(zero);
			if(r)goto rollback_bit;
			if(unlikely(!(n=zalloc(sizeof(*n))))){r=ENOMEM;goto rollback_bit;}
			n->sb=sb,n->ino=ino,n->refs=1,n->mode=mode;
			n->links=S_ISDIR(mode)?2:1,n->parent_ino=parent;
			if(name)strlcpy(n->name,name,sizeof(n->name));
			if(sb->has_extents){
				n->flags|=EXT_EXTENTS_FL;
				n->block[0]=EXT_EXT_MAGIC;
				n->block[1]=4;
			}
			if(unlikely((r=ext_inode_sync(n))!=0)){free(n);n=NULL;goto rollback_bit;}
			sb->groups[g].free_inodes--,sb->free_inodes--;
			if(S_ISDIR(mode))sb->groups[g].used_dirs++;
			if(unlikely((r=ext_group_sync(sb,g))!=0)||
			   unlikely((r=ext_super_sync(sb,false))!=0))goto rollback_node;
			n->next=sb->nodes,sb->nodes=n;
			*out=n;
			r=0;
			goto done;
rollback_node:
			sb->groups[g].free_inodes++,sb->free_inodes++;
			if(S_ISDIR(mode)&&sb->groups[g].used_dirs)sb->groups[g].used_dirs--;
			free(n);n=NULL;
rollback_bit:
			ext_bitmap_write_bit(sb,sb->groups[g].inode_bitmap,bit,false);
			goto done;
		}
		r=EIO,sb->read_only=true;
		goto done;
	}
done:
	free(bitmap);
	return r;
}

static int ext_xattr_release(ext_node*node){
	ext_super*sb=node->sb;
	uint8_t*raw;
	uint64_t block=node->file_acl,saved_sectors=node->sectors;
	uint32_t refs;
	int r;
	if(!block)return 0;
	if(unlikely(block<sb->first_data_block||block>=sb->blocks_count))RET(EIO);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	r=ext_block_read(sb,block,raw);
	if(!r&&unlikely(ext_get_le32(raw)!=EXT_XATTR_MAGIC||
		ext_get_le32(raw+8)!=1||!(refs=ext_get_le32(raw+4))))r=EIO;
	if(r){free(raw);return r;}
	node->file_acl=0;
	if(node->sectors>=sb->block_size/512U)node->sectors-=sb->block_size/512U;
	else node->sectors=0;
	if(unlikely((r=ext_inode_sync(node))!=0)){
		node->file_acl=block,node->sectors=saved_sectors;
		free(raw);
		return r;
	}
	if(refs>1){
		ext_put_le32(raw+4,refs-1);
		r=ext_block_write(sb,block,raw);
	}else r=ext_block_free(sb,block);
	free(raw);
	return r;
}

int ext_inode_release(ext_node*node){
	ext_super*sb=node?node->sb:NULL;
	uint8_t*zero;
	uint64_t off;
	uint32_t g,bit;
	int r;
	if(unlikely(!sb||node->ino==EXT_ROOT_INO))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	if(unlikely((r=ext_drop_blocks(node,0,true))!=0))RET(r);
	if(unlikely((r=ext_xattr_release(node))!=0))RET(r);
	if(unlikely((r=ext_inode_location(sb,node->ino,&off,&g,&bit))!=0))RET(r);
	if(unlikely(!(zero=zalloc(sb->inode_size))))RET(ENOMEM);
	r=ext_raw_write(sb,off,zero,sb->inode_size);
	free(zero);
	if(r)RET(r);
	if(unlikely((r=ext_bitmap_write_bit(sb,sb->groups[g].inode_bitmap,bit,false))!=0))RET(r);
	sb->groups[g].free_inodes++,sb->free_inodes++;
	if(ext_node_is_dir(node)&&sb->groups[g].used_dirs)sb->groups[g].used_dirs--;
	if(unlikely((r=ext_group_sync(sb,g))!=0))RET(r);
	return ext_super_sync(sb,false);
}

static int ext_read_groups(ext_super*sb){
	uint8_t*raw;
	uint64_t table_blocks,limit,first,metadata_end;
	uint64_t total_free_blocks=0,total_free_inodes=0;
	uint32_t g,valid_inodes,table_first_group,table_last_group;
	int r=0;
	if(unlikely(sb->group_count>SIZE_MAX/sizeof(*sb->groups)))RET(EOVERFLOW);
	if(unlikely(!(sb->groups=zalloc((size_t)sb->group_count*sizeof(*sb->groups)))))RET(ENOMEM);
	if(unlikely(!(raw=malloc(sb->desc_size))))RET(ENOMEM);
	table_blocks=((uint64_t)sb->inodes_per_group*sb->inode_size+sb->block_size-1)/sb->block_size;
	for(g=0;g<sb->group_count;g++){
		ext_group*x=&sb->groups[g];
		r=ext_raw_read(sb,ext_desc_offset(sb,g),raw,sb->desc_size);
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
		if(unlikely(!x->block_bitmap||x->block_bitmap>=limit||
			!x->inode_bitmap||x->inode_bitmap>=limit||
			!x->inode_table||x->inode_table>=limit||
			table_blocks>limit-x->inode_table)){r=EINVAL;break;}
		if(unlikely(x->block_bitmap==x->inode_bitmap||
			(x->block_bitmap>=x->inode_table&&
			 x->block_bitmap-x->inode_table<table_blocks)||
			(x->inode_bitmap>=x->inode_table&&
			 x->inode_bitmap-x->inode_table<table_blocks))){r=EINVAL;break;}
		if(unlikely(ext_fixed_metadata_block(sb,x->block_bitmap)||
			ext_fixed_metadata_block(sb,x->inode_bitmap)||
			ext_fixed_metadata_block(sb,x->inode_table)||
			ext_fixed_metadata_block(sb,x->inode_table+table_blocks-1))){
			r=EINVAL;break;
		}
		table_first_group=(uint32_t)((x->inode_table-sb->first_data_block)/
			sb->blocks_per_group);
		table_last_group=(uint32_t)((x->inode_table+table_blocks-1-
			sb->first_data_block)/sb->blocks_per_group);
		if(unlikely(table_first_group!=table_last_group&&
			ext_group_has_super(sb,table_last_group))){r=EINVAL;break;}
		first=(uint64_t)sb->first_data_block+(uint64_t)g*sb->blocks_per_group;
		limit=MIN(sb->blocks_count,first+sb->blocks_per_group);
		valid_inodes=MIN(sb->inodes_per_group,
			sb->inode_count-g*sb->inodes_per_group);
		if(unlikely(x->free_blocks>limit-first||x->free_inodes>valid_inodes||
			x->used_dirs>valid_inodes)){r=EINVAL;break;}
		total_free_blocks+=x->free_blocks,total_free_inodes+=x->free_inodes;
		if(!(sb->incompat&EXT_INCOMPAT_FLEX_BG)){
			if(unlikely(x->block_bitmap<first||x->block_bitmap>=limit||
				x->inode_bitmap<first||x->inode_bitmap>=limit||
				x->inode_table<first||table_blocks>limit-x->inode_table)){
				r=EINVAL;break;
			}
			if(ext_group_has_super(sb,g)){
				metadata_end=first+1+sb->gdt_blocks+sb->reserved_gdt_blocks;
				if(unlikely(x->block_bitmap<metadata_end||
					x->inode_bitmap<metadata_end||x->inode_table<metadata_end)){
					r=EINVAL;break;
				}
			}
		}
	}
	free(raw);
	if(!r&&unlikely(total_free_blocks!=sb->free_blocks||
		total_free_inodes!=sb->free_inodes)){
		if(!sb->read_only)r=EINVAL;
		else sb->free_blocks=total_free_blocks,sb->free_inodes=(uint32_t)total_free_inodes;
	}
	return r;
}

static int ext_validate_super(ext_super*sb){
	uint64_t disk_bytes,fs_bytes,gdt_off,gdt_bytes;
	uint64_t data_blocks,groups_by_blocks,groups_by_inodes;
	uint32_t log,rev;
	const uint32_t supported_incompat=EXT_INCOMPAT_FILETYPE|
		EXT_INCOMPAT_RECOVER|EXT_INCOMPAT_EXTENTS|EXT_INCOMPAT_64BIT|
		EXT_INCOMPAT_FLEX_BG|EXT_INCOMPAT_CSUM_SEED;
	const uint32_t understood_ro=EXT_RO_SPARSE_SUPER|EXT_RO_LARGE_FILE|
		EXT_RO_BTREE_DIR|EXT_RO_HUGE_FILE|EXT_RO_GDT_CSUM|EXT_RO_DIR_NLINK|
		EXT_RO_EXTRA_ISIZE|EXT_RO_QUOTA|EXT_RO_METADATA_CSUM|EXT_RO_READONLY|
		EXT_RO_PROJECT|EXT_RO_VERITY|EXT_RO_ORPHAN_PRESENT;
	if(unlikely(ext_get_le16(sb->raw_super+56)!=EXT_MAGIC))RET(EINVAL);
	log=ext_get_le32(sb->raw_super+24);
	if(unlikely(log>6))RET(EINVAL);
	sb->block_size=EXT_MIN_BLOCK_SIZE<<log;
	if(unlikely(sb->block_size>EXT_MAX_BLOCK_SIZE))RET(EINVAL);
	sb->inode_count=ext_get_le32(sb->raw_super);
	sb->blocks_count=ext_get_le32(sb->raw_super+4);
	sb->first_data_block=ext_get_le32(sb->raw_super+20);
	sb->blocks_per_group=ext_get_le32(sb->raw_super+32);
	sb->inodes_per_group=ext_get_le32(sb->raw_super+40);
	rev=ext_get_le32(sb->raw_super+76);
	if(unlikely(rev>1))RET(ENOTSUP);
	sb->first_ino=rev?ext_get_le32(sb->raw_super+84):11;
	sb->inode_size=rev?ext_get_le16(sb->raw_super+88):EXT_GOOD_OLD_INODE_SIZE;
	sb->compat=ext_get_le32(sb->raw_super+92);
	sb->incompat=ext_get_le32(sb->raw_super+96);
	sb->ro_compat=ext_get_le32(sb->raw_super+100);
	sb->has_filetype=has_bit(sb->incompat,EXT_INCOMPAT_FILETYPE);
	sb->has_extents=has_bit(sb->incompat,EXT_INCOMPAT_EXTENTS);
	sb->has_64bit=has_bit(sb->incompat,EXT_INCOMPAT_64BIT);
	if(sb->has_64bit)sb->blocks_count|=(uint64_t)ext_get_le32(sb->raw_super+336)<<32;
	sb->free_blocks=ext_get_le32(sb->raw_super+12);
	if(sb->has_64bit)sb->free_blocks|=(uint64_t)ext_get_le32(sb->raw_super+344)<<32;
	sb->reserved_blocks=ext_get_le32(sb->raw_super+8);
	if(sb->has_64bit)
		sb->reserved_blocks|=(uint64_t)ext_get_le32(sb->raw_super+340)<<32;
	sb->free_inodes=ext_get_le32(sb->raw_super+16);
	sb->reserved_gdt_blocks=sb->compat&EXT_COMPAT_RESIZE_INODE?
		ext_get_le16(sb->raw_super+206):0;
	if(unlikely(!sb->inode_count||!sb->blocks_count||!sb->blocks_per_group||
		!sb->inodes_per_group))RET(EINVAL);
	if(unlikely(sb->first_ino<=EXT_ROOT_INO||sb->first_ino>sb->inode_count))RET(EINVAL);
	if(unlikely(sb->block_size==1024?sb->first_data_block!=1:sb->first_data_block!=0))RET(EINVAL);
	if(unlikely(sb->blocks_per_group>sb->block_size*8U||
		sb->inodes_per_group>sb->block_size*8U))RET(EINVAL);
	if(unlikely(sb->inode_size<EXT_GOOD_OLD_INODE_SIZE||
		sb->inode_size>sb->block_size||(sb->inode_size&(sb->inode_size-1))))RET(EINVAL);
	if(unlikely((uint64_t)sb->inodes_per_group*sb->inode_size>
		(uint64_t)sb->blocks_per_group*sb->block_size))RET(EINVAL);
	if(unlikely(sb->incompat&~supported_incompat))RET(ENOTSUP);
	if(unlikely(sb->ro_compat&EXT_RO_BIGALLOC))RET(ENOTSUP);
	if(unlikely(sb->incompat&EXT_INCOMPAT_META_BG))RET(ENOTSUP);
	if(sb->ro_compat&~understood_ro)sb->read_only=true;
	if(sb->ro_compat&(EXT_RO_GDT_CSUM|EXT_RO_METADATA_CSUM|EXT_RO_READONLY|
		EXT_RO_DIR_NLINK|EXT_RO_QUOTA|EXT_RO_VERITY|EXT_RO_ORPHAN_PRESENT))
		sb->read_only=true;
	/* A clean journaled volume can be updated synchronously without replay. */
	if(sb->compat&EXT_COMPAT_ORPHAN_FILE)sb->read_only=true;
	if(sb->incompat&(EXT_INCOMPAT_RECOVER|EXT_INCOMPAT_CSUM_SEED))sb->read_only=true;
	if(sb->disk->read_only)sb->read_only=true;
	sb->desc_size=sb->has_64bit?ext_get_le16(sb->raw_super+254):32;
	if(!sb->desc_size)sb->desc_size=32;
	if(unlikely(sb->desc_size<(sb->has_64bit?64U:32U)||
		sb->desc_size>sb->block_size||
		(sb->desc_size&(sb->desc_size-1))))RET(EINVAL);
	if(unlikely(sb->blocks_count<=sb->first_data_block))RET(EINVAL);
	data_blocks=sb->blocks_count-sb->first_data_block;
	groups_by_blocks=(data_blocks+sb->blocks_per_group-1)/sb->blocks_per_group;
	groups_by_inodes=((uint64_t)sb->inode_count+sb->inodes_per_group-1)/sb->inodes_per_group;
	if(unlikely(!groups_by_blocks||groups_by_blocks!=groups_by_inodes||
		groups_by_blocks>UINT32_MAX))RET(EINVAL);
	sb->group_count=(uint32_t)groups_by_blocks;
	if(unlikely(sb->free_blocks>sb->blocks_count||
		sb->reserved_blocks>sb->blocks_count||sb->free_inodes>sb->inode_count))RET(EINVAL);
	if(unlikely(sb->group_count>UINT64_MAX/sb->desc_size))RET(EOVERFLOW);
	gdt_bytes=(uint64_t)sb->group_count*sb->desc_size;
	sb->gdt_blocks=(uint32_t)((gdt_bytes+sb->block_size-1)/sb->block_size);
	if(unlikely(sb->reserved_gdt_blocks>sb->block_size/4U||
		(uint64_t)1+sb->gdt_blocks+sb->reserved_gdt_blocks>sb->blocks_per_group))
		RET(EINVAL);
	if(unlikely(sb->disk->capacity>UINT64_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
	disk_bytes=sb->disk->capacity*BLOCK_SECTOR_SIZE;
	if(unlikely(sb->blocks_count>disk_bytes/sb->block_size))RET(EIO);
	fs_bytes=sb->blocks_count*sb->block_size;
	gdt_off=(uint64_t)(sb->first_data_block+1)*sb->block_size;
	if(unlikely(gdt_off>fs_bytes||gdt_bytes>fs_bytes-gdt_off))RET(EINVAL);
	return 0;
}

static int ext_mount_initial(filesystem*fs,file*root){
	ext_super*sb;
	ext_node*n,*next;
	gendisk*disk=fs?fs->source:NULL;
	uint16_t state;
	int r;
	if(unlikely(!fs||!root||!disk))RET(EINVAL);
	fs->dev=disk->dev;
	if(unlikely(!(sb=zalloc(sizeof(*sb)))))RET(ENOMEM);
	sb->disk=disk,sb->fs=fs;
	sb->read_only=has_bit(fs->mount_flags,MS_RDONLY);
	mutex_init(&sb->lock,"ext4");
	if(unlikely((r=blk_claim(disk,fs))!=0))goto fail;
	sb->claimed=true;
	if(unlikely((r=ext_raw_read(sb,1024,sb->raw_super,sizeof(sb->raw_super)))!=0))goto fail;
	if(unlikely((r=ext_validate_super(sb))!=0))goto fail;
	state=ext_get_le16(sb->raw_super+58);
	sb->mounted_dirty=!(state&EXT_VALID_FS)||has_bit(state,EXT_ERROR_FS);
	if(sb->mounted_dirty)sb->read_only=true;
	if(sb->read_only)fs->mount_flags|=MS_RDONLY;
	if(unlikely((r=ext_read_groups(sb))!=0))goto fail;
	if(unlikely(!(sb->root=ext_node_get(sb,EXT_ROOT_INO,EXT_ROOT_INO,"")))){r=EIO;goto fail;}
	if(unlikely(!ext_node_is_dir(sb->root)||!sb->root->links||
		sb->root->size<sb->block_size)){r=EINVAL;goto fail;}
	fs->userdata=sb;
	ext_attach(root,sb->root);
	root->type=FILE_FOLDER;
	if(!sb->read_only){
		if(unlikely((r=ext_super_sync(sb,false))!=0))goto attached_fail;
		if(unlikely((r=blk_flush(sb->disk))!=0))goto attached_fail;
	}
	log_info("mounted %s ext volume: %u byte blocks, %u groups%s",
		fs->name,sb->block_size,sb->group_count,sb->read_only?" (read-only)":"");
	return 0;
attached_fail:
	root->userdata=NULL;
	ext_node_unref_locked(sb->root);
	ext_node_unref_locked(sb->root);
	fs->userdata=NULL;
fail:
	if(sb->claimed)blk_release(disk,fs);
	for(n=sb->nodes;n;n=next){next=n->next;free(n);}
	free(sb->groups);
	free(sb);
	return r;
}

int ext_super_mount(filesystem*fs,file*root){
	ext_super*sb;
	if(unlikely(!fs||!root))RET(EINVAL);
	if(!(sb=fs->userdata))return ext_mount_initial(fs,root);
	mutex_lock(&sb->lock);
	ext_attach(root,sb->root);
	root->type=FILE_FOLDER;
	mutex_unlock(&sb->lock);
	return 0;
}

int ext_super_umount(filesystem*fs){
	ext_super*sb=fs?fs->userdata:NULL;
	ext_node*n,*next;
	int r=0;
	if(unlikely(!sb))RET(EINVAL);
	mutex_lock(&sb->lock);
	if(!sb->read_only){
		r=ext_super_sync(sb,true);
		if(!r)r=blk_flush(sb->disk);
	}
	if(sb->root){ext_node_unref_locked(sb->root);sb->root=NULL;}
	for(n=sb->nodes;n;n=next){next=n->next;free(n);}
	sb->nodes=NULL;
	mutex_unlock(&sb->lock);
	if(sb->claimed)blk_release(sb->disk,fs);
	free(sb->groups);
	free(sb);
	fs->userdata=NULL;
	return r;
}

int ext_mount(file*at,gendisk*disk,const char*name,filesystem**out){
	if(unlikely(!at||!disk))RET(EINVAL);
	return filesystem_mount(at,"ext4",name?:disk->name,disk,out);
}
