/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * FAT volume, allocation table and cluster-chain handling
 */

#include"../fat.h"

static uint32_t fat_eoc(fat_super*sb){
	switch(sb->kind){
		case FAT_KIND_12:return 0x0fff;
		case FAT_KIND_16:return 0xffff;
		default:return 0x0fffffff;
	}
}

bool fat_cluster_valid(fat_super*sb,uint32_t cluster){
	return sb&&cluster>=2&&cluster<=sb->max_cluster;
}

bool fat_value_eoc(fat_super*sb,uint32_t value){
	if(!sb)return false;
	if(sb->kind==FAT_KIND_12)return value>=0x0ff8;
	if(sb->kind==FAT_KIND_16)return value>=0xfff8;
	return (value&0x0fffffff)>=0x0ffffff8;
}

bool fat_value_bad(fat_super*sb,uint32_t value){
	if(!sb)return true;
	if(sb->kind==FAT_KIND_12)return value==0x0ff7;
	if(sb->kind==FAT_KIND_16)return value==0xfff7;
	return (value&0x0fffffff)==0x0ffffff7;
}

bool fat_value_reserved(fat_super*sb,uint32_t value){
	if(!sb)return true;
	if(sb->kind==FAT_KIND_12)return value>=0x0ff0&&value<=0x0ff6;
	if(sb->kind==FAT_KIND_16)return value>=0xfff0&&value<=0xfff6;
	value&=0x0fffffff;
	return value>=0x0ffffff0&&value<=0x0ffffff6;
}

uint64_t fat_cluster_offset(fat_super*sb,uint32_t cluster){
	return ((uint64_t)sb->first_data_sector+
		(uint64_t)(cluster-2)*sb->sectors_per_cluster)*sb->bytes_per_sector;
}

int fat_check_media(fat_super*sb){
	if(!sb||!sb->disk)RET(EINVAL);
	if(!blk_disk_media_present(sb->disk))RET(ENOMEDIUM);
	if(sb->media_generation&&sb->media_generation!=blk_disk_media_generation(sb->disk))RET(ESTALE);
	return 0;
}

int fat_flush_media(fat_super*sb){
	int r;
	if((r=fat_check_media(sb)))return r;
	if(sb->read_only)return 0;
	return blk_flush(sb->disk);
}

static int raw_transfer(fat_super*sb,sector_t sector,void*data,size_t bytes,bool write){
	int r;
	if((r=fat_check_media(sb)))return r;
	if(write)return blk_write_owner(sb->disk,sector,data,bytes,sb);
	return blk_read(sb->disk,sector,data,bytes);
}

static int raw_io(fat_super*sb,uint64_t off,void*data,size_t len,bool write){
	uint64_t disk_bytes,base;
	size_t done=0,inside,chunk;
	unsigned block;
	uint8_t*bounce;
	int r=0;
	if(unlikely(!sb||!sb->disk||(!data&&len)))RET(EINVAL);
	if(!len)return 0;
	if((r=fat_check_media(sb)))return r;
	if(unlikely(sb->disk->capacity>UINT64_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
	disk_bytes=sb->disk->capacity*BLOCK_SECTOR_SIZE;
	if(unlikely(off>disk_bytes||len>disk_bytes-off))RET(EIO);
	block=sb->disk->logical_block_size?:BLOCK_SECTOR_SIZE;
	if(unlikely(block<BLOCK_SECTOR_SIZE||block%BLOCK_SECTOR_SIZE))RET(EINVAL);
	if(unlikely(!(bounce=malloc(block))))RET(ENOMEM);
	while(done<len){
		base=((off+done)/block)*block;
		inside=(size_t)((off+done)-base);
		if(!inside&&(chunk=(len-done)/block*block)){
			r=raw_transfer(sb,base/BLOCK_SECTOR_SIZE,(uint8_t*)data+done,chunk,write);
		}else{
			chunk=MIN(len-done,(size_t)block-inside);
			r=raw_transfer(sb,base/BLOCK_SECTOR_SIZE,bounce,block,false);
			if(!r&&write){
				memcpy(bounce+inside,(uint8_t*)data+done,chunk);
				r=raw_transfer(sb,base/BLOCK_SECTOR_SIZE,bounce,block,true);
			}else if(!r)memcpy((uint8_t*)data+done,bounce+inside,chunk);
		}
		if(unlikely(r))break;
		done+=chunk;
	}
	free(bounce);
	return r;
}

int fat_raw_read(fat_super*sb,uint64_t off,void*data,size_t len){
	return raw_io(sb,off,data,len,false);
}

int fat_raw_write(fat_super*sb,uint64_t off,const void*data,size_t len){
	if(unlikely(sb&&sb->read_only))RET(EROFS);
	/* Directory slots and table entries are both written here; the window may hold either. */
	if(sb)sb->dir_window_valid=false,sb->dir_version++;
	return raw_io(sb,off,(void*)data,len,true);
}

static uint64_t entry_offset(fat_super*sb,uint32_t cluster){
	if(sb->kind==FAT_KIND_12)return cluster+(cluster/2);
	if(sb->kind==FAT_KIND_16)return (uint64_t)cluster*2;
	return (uint64_t)cluster*4;
}

int fat_entry_get(fat_super*sb,uint32_t cluster,uint32_t*value){
	uint8_t raw[4]={0};
	uint64_t off;
	size_t len;
	int r;
	if(unlikely(!sb||!value||cluster>sb->max_cluster))RET(EINVAL);
	off=((uint64_t)sb->first_fat_sector+
		(uint64_t)sb->active_fat*sb->sectors_per_fat)*sb->bytes_per_sector+
		entry_offset(sb,cluster);
	len=sb->kind==FAT_KIND_32?4:2;
	if(unlikely((r=fat_raw_read(sb,off,raw,len))!=0))RET(r);
	if(sb->kind==FAT_KIND_12){
		uint32_t v=fat_get_le16(raw);
		*value=(cluster&1)?v>>4:v&0x0fff;
	}else if(sb->kind==FAT_KIND_16)*value=fat_get_le16(raw);
	else *value=fat_get_le32(raw)&0x0fffffff;
	return 0;
}

int fat_entry_set(fat_super*sb,uint32_t cluster,uint32_t value){
	uint8_t raw[4];
	uint64_t rel,off;
	uint32_t old,v;
	size_t len;
	unsigned copy;
	int r;
	if(unlikely(!sb||cluster>sb->max_cluster))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	sb->chains++;
	rel=entry_offset(sb,cluster);
	len=sb->kind==FAT_KIND_32?4:2;
	for(copy=0;copy<sb->fat_count;copy++){
		if(!sb->mirror_fats&&copy!=sb->active_fat)continue;
		off=((uint64_t)sb->first_fat_sector+
			(uint64_t)copy*sb->sectors_per_fat)*sb->bytes_per_sector+rel;
		if(unlikely((r=fat_raw_read(sb,off,raw,len))!=0)){
			sb->read_only=true;
			RET(r);
		}
		if(sb->kind==FAT_KIND_12){
			old=fat_get_le16(raw);
			v=(cluster&1)?((old&0x000f)|((value&0x0fff)<<4)):
				((old&0xf000)|(value&0x0fff));
			fat_put_le16(raw,(uint16_t)v);
		}else if(sb->kind==FAT_KIND_16)
			fat_put_le16(raw,(uint16_t)value);
		else{
			old=fat_get_le32(raw);
			fat_put_le32(raw,(old&0xf0000000)|(value&0x0fffffff));
		}
		if(unlikely((r=fat_raw_write(sb,off,raw,len))!=0)){
			sb->read_only=true;
			RET(r);
		}
	}
	return 0;
}

int fat_chain_nth(fat_super*sb,uint32_t start,uint32_t index,uint32_t*out){
	uint32_t cur=start,next;
	unsigned walked=0;
	int r;
	if(unlikely(!sb||!out||!fat_cluster_valid(sb,start)))RET(EIO);
	while(index--){
		if(unlikely(++walked>sb->data_clusters))RET(ELOOP);
		if(unlikely((r=fat_entry_get(sb,cur,&next))!=0))RET(r);
		if(fat_value_bad(sb,next)||fat_value_reserved(sb,next))RET(EIO);
		if(fat_value_eoc(sb,next)||!fat_cluster_valid(sb,next))RET(EIO);
		cur=next;
	}
	*out=cur;
	return 0;
}

int fat_zero_cluster(fat_super*sb,uint32_t cluster){
	uint8_t*zero;
	size_t bytes;
	int r;
	if(unlikely(!fat_cluster_valid(sb,cluster)))RET(EINVAL);
	bytes=(size_t)sb->bytes_per_sector*sb->sectors_per_cluster;
	if(unlikely(!(zero=zalloc(bytes))))RET(ENOMEM);
	r=fat_raw_write(sb,fat_cluster_offset(sb,cluster),zero,bytes);
	free(zero);
	return r;
}

int fat_fsinfo_sync(fat_super*sb){
	uint8_t sector[512];
	uint64_t off;
	int r;
	if(
		!sb||sb->kind!=FAT_KIND_32||!sb->fsinfo_sector||
		sb->fsinfo_sector>=sb->reserved_sectors||sb->read_only
	)return 0;
	off=(uint64_t)sb->fsinfo_sector*sb->bytes_per_sector;
	if(unlikely((r=fat_raw_read(sb,off,sector,sizeof(sector)))!=0))RET(r);
	if(
		fat_get_le32(sector)!=0x41615252||
		fat_get_le32(sector+484)!=0x61417272||
		fat_get_le32(sector+508)!=0xaa550000
	)return 0;
	fat_put_le32(sector+488,0xffffffff);
	fat_put_le32(sector+492,sb->free_hint);
	return fat_raw_write(sb,off,sector,sizeof(sector));
}

int fat_cluster_alloc(fat_super*sb,uint32_t*cluster){
	uint32_t cur,start,value;
	int r;
	if(unlikely(!sb||!cluster))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	start=fat_cluster_valid(sb,sb->free_hint)?sb->free_hint:2;
	cur=start;
	do{
		if(unlikely((r=fat_entry_get(sb,cur,&value))!=0))RET(r);
		if(value==0){
			if(unlikely((r=fat_entry_set(sb,cur,fat_eoc(sb)))!=0))RET(r);
			if(unlikely((r=fat_zero_cluster(sb,cur))!=0)){
				fat_entry_set(sb,cur,0);
				RET(r);
			}
			sb->free_hint=cur==sb->max_cluster?2:cur+1;
			fat_fsinfo_sync(sb);
			*cluster=cur;
			return 0;
		}
		cur=cur==sb->max_cluster?2:cur+1;
	}while(cur!=start);
	RET(ENOSPC);
}

int fat_chain_free(fat_super*sb,uint32_t start){
	uint32_t cur=start,next;
	unsigned walked=0;
	int first=0,r;
	if(!start)return 0;
	if(unlikely(!fat_cluster_valid(sb,start)))RET(EIO);
	while(fat_cluster_valid(sb,cur)){
		if(unlikely(++walked>sb->data_clusters)){
			if(!first)first=ELOOP;
			break;
		}
		if(unlikely((r=fat_entry_get(sb,cur,&next))!=0)){
			if(!first)first=r;
			break;
		}
		if(unlikely((r=fat_entry_set(sb,cur,0))!=0)){
			if(!first)first=r;
			break;
		}
		if(fat_value_eoc(sb,next))break;
		if(fat_value_bad(sb,next)||fat_value_reserved(sb,next)||!fat_cluster_valid(sb,next)){
			if(!first)first=EIO;
			break;
		}
		cur=next;
	}
	if(start<sb->free_hint)sb->free_hint=start;
	fat_fsinfo_sync(sb);
	return first;
}

static int chain_count(fat_node*node,uint32_t*count,uint32_t*tail){
	fat_super*sb=node->sb;
	uint32_t cur=node->start,next,n=0;
	int r;
	if(!cur){
		*count=0;
		if(tail)*tail=0;
		return 0;
	}
	if(unlikely(!fat_cluster_valid(sb,cur)))RET(EIO);
	for(;;){
		if(unlikely(++n>sb->data_clusters))RET(ELOOP);
		if(unlikely((r=fat_entry_get(sb,cur,&next))!=0))RET(r);
		if(fat_value_eoc(sb,next))break;
		if(fat_value_bad(sb,next)||fat_value_reserved(sb,next)||!fat_cluster_valid(sb,next))RET(EIO);
		cur=next;
	}
	*count=n;
	if(tail)*tail=cur;
	return 0;
}

int fat_chain_resize(fat_node*node,uint32_t want){
	fat_super*sb;
	uint32_t have=0,tail=0,first_new=0,new_tail=0,c,next,keep;
	int r;
	if(unlikely(!node||!(sb=node->sb)))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	if(unlikely((r=chain_count(node,&have,&tail))!=0))RET(r);
	if(have==want)return 0;
	if(want==0){
		c=node->start;
		node->start=0;
		return fat_chain_free(sb,c);
	}
	if(have<want){
		while(have<want){
			if(unlikely((r=fat_cluster_alloc(sb,&c))!=0))goto grow_fail;
			if(!first_new)first_new=c;
			if(new_tail&&unlikely((r=fat_entry_set(sb,new_tail,c))!=0)){
				fat_chain_free(sb,c);
				goto grow_fail;
			}
			new_tail=c,have++;
		}
		if(tail){
			if(unlikely((r=fat_entry_set(sb,tail,first_new))!=0))goto grow_fail;
		}else node->start=first_new;
		return 0;
	grow_fail:
		if(first_new)fat_chain_free(sb,first_new);
		return r;
	}
	if(unlikely((r=fat_chain_nth(sb,node->start,want-1,&keep))!=0))RET(r);
	if(unlikely((r=fat_entry_get(sb,keep,&next))!=0))RET(r);
	if(unlikely((r=fat_entry_set(sb,keep,fat_eoc(sb)))!=0))RET(r);
	if(!fat_value_eoc(sb,next)&&fat_cluster_valid(sb,next))return fat_chain_free(sb,next);
	return 0;
}

fat_node*fat_node_ref(fat_node*node){
	if(node)node->refs++;
	return node;
}

static uint64_t location_ino(uint32_t parent,uint32_t index){
	return (((uint64_t)parent<<32)|index)+2;
}

static size_t node_bucket(uint64_t key,size_t buckets){
	key^=key>>33;
	key*=0xff51afd7ed558ccdULL;
	key^=key>>33;
	return (size_t)key&(buckets-1);
}

static fat_node*node_find_location(fat_super*sb,uint32_t parent,uint32_t index){
	if(!sb->node_buckets)return NULL;
	size_t bucket=node_bucket(location_ino(parent,index),sb->node_buckets);
	for(fat_node*node=sb->location_index[bucket];node;node=node->location_next)
		if(!node->unlinked&&node->parent_cluster==parent&&node->dir_index==index)return node;
	return NULL;
}

static bool node_ino_used(fat_super*sb,uint64_t ino){
	size_t bucket=node_bucket(ino,sb->node_buckets);
	for(fat_node*node=sb->inode_index[bucket];node;node=node->inode_next)
		if(node->ino==ino)return true;
	return false;
}

static void node_index_insert(fat_node*node){
	fat_super*sb=node->sb;
	size_t location=node_bucket(location_ino(node->parent_cluster,node->dir_index),sb->node_buckets);
	size_t inode=node_bucket(node->ino,sb->node_buckets);
	node->location_next=sb->location_index[location],sb->location_index[location]=node;
	node->inode_next=sb->inode_index[inode],sb->inode_index[inode]=node;
}

static void node_location_remove(fat_node*node){
	fat_super*sb=node->sb;
	size_t bucket=node_bucket(location_ino(node->parent_cluster,node->dir_index),sb->node_buckets);
	for(fat_node**at=&sb->location_index[bucket];*at;at=&(*at)->location_next)if(*at==node){
		*at=node->location_next;
		return;
	}
}

static bool node_index_grow(fat_super*sb){
	if(sb->node_buckets&&sb->node_count<sb->node_buckets*2)return true;
	size_t buckets=sb->node_buckets?sb->node_buckets*2:64;
	if(buckets<sb->node_buckets||buckets>SIZE_MAX/sizeof(fat_node*))return false;
	fat_node**locations=zalloc(buckets*sizeof(*locations));
	fat_node**inodes=zalloc(buckets*sizeof(*inodes));
	if(!locations||!inodes){
		free(locations),free(inodes);
		return false;
	}
	free(sb->location_index),free(sb->inode_index);
	sb->location_index=locations,sb->inode_index=inodes,sb->node_buckets=buckets;
	for(fat_node*node=sb->nodes;node;node=node->next)if(!node->root)node_index_insert(node);
	return true;
}

uint64_t fat_dirent_ino_locked(fat_super*sb,const fat_dirent*de){
	fat_node*node=node_find_location(sb,de->parent_cluster,de->index);
	return node?node->ino:location_ino(de->parent_cluster,de->index);
}

void fat_node_relocate_locked(fat_node*node,uint32_t parent,uint32_t index){
	fat_super*sb=node->sb;
	node_location_remove(node);
	node->parent_cluster=parent,node->dir_index=index;
	size_t bucket=node_bucket(location_ino(parent,index),sb->node_buckets);
	node->location_next=sb->location_index[bucket],sb->location_index[bucket]=node;
}

static void node_unlink_cache(fat_node*node){
	fat_super*sb=node->sb;
	fat_node**at;
	if(!node->root){
		node_location_remove(node);
		size_t bucket=node_bucket(node->ino,sb->node_buckets);
		for(at=&sb->inode_index[bucket];*at;at=&(*at)->inode_next)if(*at==node){
			*at=node->inode_next;
			break;
		}
		sb->node_count--;
	}
	for(at=&node->sb->nodes;*at;at=&(*at)->next)if(*at==node){
		*at=node->next;
		return;
	}
}

void fat_node_unref_locked(fat_node*node){
	if(!node||!node->refs||--node->refs)return;
	/*
	 * Keep live directory entries cached for the lifetime of the mount.  FAT
	 * has no persistent inode number, so dropping the cache entry here would
	 * assign a different st_ino on the next lookup of the same file.
	 */
	if(!node->unlinked&&!node->root)return;
	node_unlink_cache(node);
	if(node->unlinked&&node->start)fat_chain_free(node->sb,node->start);
	free(node);
}

fat_node*fat_node_get_locked(fat_super*sb,const fat_dirent*de){
	fat_node*n=node_find_location(sb,de->parent_cluster,de->index);
	if(n)return fat_node_ref(n);
	if(unlikely(!node_index_grow(sb)))return NULL;
	if(unlikely(!(n=zalloc(sizeof(*n)))))return NULL;
	n->sb=sb,n->refs=1,n->attr=de->attr;
	n->directory=has_bit(de->attr,FAT_ATTR_DIRECTORY);
	n->start=de->start,n->size=de->size,n->dir_index=de->index;
	n->lfn_count=de->lfn_count;
	n->parent_cluster=de->parent_cluster;
	n->ino=location_ino(de->parent_cluster,de->index);
	if(node_ino_used(sb,n->ino)){
		do{
			n->ino=sb->next_ino++;
			if(!sb->next_ino)sb->next_ino=1ULL<<63;
		}while(node_ino_used(sb,n->ino));
	}
	n->next=sb->nodes,sb->nodes=n;
	sb->node_count++;
	node_index_insert(n);
	return n;
}

void fat_attach(file*fo,fat_node*node){
	fo->userdata=fat_node_ref(node);
	fo->type=node->directory?FILE_FOLDER:FILE_NORMAL;
	fo->ino=node->ino;
	fo->mode=S_IRUSR|S_IRGRP|S_IROTH;
	if(node->directory)fo->mode|=S_IXUSR|S_IXGRP|S_IXOTH;
	if(!node->sb->read_only&&!has_bit(node->attr,FAT_ATTR_READ_ONLY))
		fo->mode|=S_IWUSR|S_IWGRP|S_IWOTH;
}
