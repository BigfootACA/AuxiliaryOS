/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * FAT volume, allocation table and cluster-chain handling
 */

#include"fat.h"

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

static int raw_io(fat_super*sb,uint64_t off,void*data,size_t len,bool write){
	uint64_t disk_bytes,base;
	size_t done=0,inside,chunk;
	unsigned block;
	uint8_t*bounce;
	int r=0;
	if(unlikely(!sb||!sb->disk||(!data&&len)))RET(EINVAL);
	if(!len)return 0;
	if(unlikely(sb->disk->capacity>UINT64_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
	disk_bytes=sb->disk->capacity*BLOCK_SECTOR_SIZE;
	if(unlikely(off>disk_bytes||len>disk_bytes-off))RET(EIO);
	block=sb->disk->logical_block_size?:BLOCK_SECTOR_SIZE;
	if(unlikely(block<BLOCK_SECTOR_SIZE||block%BLOCK_SECTOR_SIZE))RET(EINVAL);
	if(unlikely(!(bounce=malloc(block))))RET(ENOMEM);
	while(done<len){
		base=((off+done)/block)*block;
		inside=(size_t)((off+done)-base);
		chunk=MIN(len-done,(size_t)block-inside);
		if(!inside&&chunk==block){
			r=write?blk_write(sb->disk,base/BLOCK_SECTOR_SIZE,(uint8_t*)data+done,block):
				blk_read(sb->disk,base/BLOCK_SECTOR_SIZE,(uint8_t*)data+done,block);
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

int fat_raw_read(fat_super*sb,uint64_t off,void*data,size_t len){
	return raw_io(sb,off,data,len,false);
}

int fat_raw_write(fat_super*sb,uint64_t off,const void*data,size_t len){
	if(unlikely(sb&&sb->read_only))RET(EROFS);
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
	if(!sb||sb->kind!=FAT_KIND_32||!sb->fsinfo_sector||
	   sb->fsinfo_sector>=sb->reserved_sectors||sb->read_only)return 0;
	off=(uint64_t)sb->fsinfo_sector*sb->bytes_per_sector;
	if(unlikely((r=fat_raw_read(sb,off,sector,sizeof(sector)))!=0))RET(r);
	if(fat_get_le32(sector)!=0x41615252||
	   fat_get_le32(sector+484)!=0x61417272||
	   fat_get_le32(sector+508)!=0xaa550000)return 0;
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
	if(!cur){*count=0;if(tail)*tail=0;return 0;}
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

static void node_unlink_cache(fat_node*node){
	fat_node**at;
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
	fat_node*n;
	/* Directory-entry locations are stable until a rename. */
	for(n=sb->nodes;n;n=n->next)if(!n->unlinked&&!n->root&&
	   n->dir_index==de->index&&n->parent_cluster==de->parent_cluster)
		return fat_node_ref(n);
	if(unlikely(!(n=zalloc(sizeof(*n)))))return NULL;
	n->sb=sb,n->refs=1,n->attr=de->attr;
	n->directory=has_bit(de->attr,FAT_ATTR_DIRECTORY);
	n->start=de->start,n->size=de->size,n->dir_index=de->index;
	n->lfn_count=de->lfn_count;
	n->parent_cluster=de->parent_cluster;
	n->ino=sb->next_ino++;
	if(unlikely(sb->next_ino==0))sb->next_ino=2;
	n->next=sb->nodes,sb->nodes=n;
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

static int fat_mount_cb(filesystem*fs,file*root){
	uint8_t boot[512];
	uint64_t disk_bytes,fat_bytes,entries;
	uint32_t total,spf,root_secs,data_secs,clusters,root_cluster=0,usable_max;
	uint16_t bps,reserved,root_entries,fsinfo=0,ext_flags=0;
	uint8_t spc,fats;
	fat_super*sb;
	gendisk*disk;
	int r;
	if(unlikely(!fs||!root))RET(EINVAL);
	if((sb=fs->userdata)){
		mutex_lock(&sb->lock);
		fat_attach(root,sb->root);
		mutex_unlock(&sb->lock);
		return 0;
	}
	if(unlikely(!(disk=fs->source)))RET(ENODEV);
	fs->dev=disk->dev;
	if(unlikely(disk->capacity>UINT64_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
	if(unlikely(!(sb=zalloc(sizeof(*sb)))))RET(ENOMEM);
	sb->disk=disk;
	if(unlikely((r=blk_claim(disk,fs))!=0))goto fail;
	sb->claimed=true;
	mutex_init(&sb->lock,"fat");
	if(unlikely((r=fat_raw_read(sb,0,boot,sizeof(boot)))!=0))goto fail;
	if(unlikely(boot[510]!=0x55||boot[511]!=0xaa)){r=EINVAL;goto fail;}
	bps=fat_get_le16(boot+11),spc=boot[13],reserved=fat_get_le16(boot+14);
	fats=boot[16],root_entries=fat_get_le16(boot+17);
	total=fat_get_le16(boot+19)?:fat_get_le32(boot+32);
	spf=fat_get_le16(boot+22)?:fat_get_le32(boot+36);
	if(unlikely(bps<512||bps>4096||(bps&(bps-1))||
	   !spc||(spc&(spc-1))||spc>128||!reserved||!fats||!total||!spf)){
		r=EINVAL;goto fail;
	}
	root_secs=((uint32_t)root_entries*32U+(bps-1))/bps;
	if(unlikely((uint64_t)reserved+(uint64_t)fats*spf+root_secs>=total)){
		r=EINVAL;goto fail;
	}
	data_secs=total-(reserved+(uint32_t)fats*spf+root_secs);
	clusters=data_secs/spc;
	if(unlikely(clusters<1)){r=EINVAL;goto fail;}
	if(clusters<4085)sb->kind=FAT_KIND_12;
	else if(clusters<65525)sb->kind=FAT_KIND_16;
	else sb->kind=FAT_KIND_32;
	usable_max=clusters+1;
	if(sb->kind==FAT_KIND_12)usable_max=MIN(usable_max,0x0fefU);
	else if(sb->kind==FAT_KIND_16)usable_max=MIN(usable_max,0xffefU);
	else usable_max=MIN(usable_max,0x0fffffefU);
	if(sb->kind==FAT_KIND_32){
		if(unlikely(root_entries||fat_get_le16(boot+22))){r=EINVAL;goto fail;}
		root_cluster=fat_get_le32(boot+44)&0x0fffffff;
		fsinfo=fat_get_le16(boot+48);
		ext_flags=fat_get_le16(boot+40);
		if(unlikely(root_cluster<2||root_cluster>usable_max)){r=EINVAL;goto fail;}
	}else if(unlikely(!root_entries||!fat_get_le16(boot+22))){r=EINVAL;goto fail;}
	fat_bytes=(uint64_t)spf*bps;
	entries=sb->kind==FAT_KIND_12?(fat_bytes*2)/3:
		fat_bytes/(sb->kind==FAT_KIND_16?2:4);
	if(unlikely(entries<clusters+2)){r=EINVAL;goto fail;}
	disk_bytes=disk->capacity*BLOCK_SECTOR_SIZE;
	if(unlikely((uint64_t)total*bps>disk_bytes)){r=EIO;goto fail;}
	sb->read_only=disk->read_only||has_bit(fs->mount_flags,MS_RDONLY);
	if(sb->read_only)fs->mount_flags|=MS_RDONLY;
	sb->mirror_fats=sb->kind!=FAT_KIND_32||!(ext_flags&0x0080);
	sb->active_fat=sb->mirror_fats?0:(uint8_t)(ext_flags&0x000f);
	if(unlikely(sb->active_fat>=fats)){r=EINVAL;goto fail;}
	sb->bytes_per_sector=bps,sb->sectors_per_cluster=spc;
	sb->fat_count=fats,sb->reserved_sectors=reserved;
	sb->root_entries=root_entries,sb->total_sectors=total;
	sb->sectors_per_fat=spf,sb->root_dir_sectors=root_secs;
	sb->first_fat_sector=reserved;
	sb->first_root_sector=reserved+(uint32_t)fats*spf;
	sb->first_data_sector=sb->first_root_sector+root_secs;
	sb->max_cluster=usable_max,sb->data_clusters=usable_max-1;
	sb->root_cluster=root_cluster,sb->free_hint=2,sb->fsinfo_sector=fsinfo;
	sb->volume_bytes=(uint64_t)total*bps;
	if(sb->kind==FAT_KIND_32&&fsinfo&&fsinfo<reserved){
		uint8_t info[512];
		if(fat_raw_read(sb,(uint64_t)fsinfo*bps,info,sizeof(info))==0&&
		   fat_get_le32(info)==0x41615252&&fat_get_le32(info+484)==0x61417272&&
		   fat_get_le32(info+508)==0xaa550000){
			uint32_t hint=fat_get_le32(info+492);
			if(fat_cluster_valid(sb,hint))sb->free_hint=hint;
		}
	}
	if(!sb->read_only&&sb->kind!=FAT_KIND_12){
		uint32_t state,clean=sb->kind==FAT_KIND_16?0x8000:0x08000000;
		if(unlikely((r=fat_entry_get(sb,1,&state))!=0))goto fail;
		sb->was_dirty=!(state&clean);
		if(unlikely((r=fat_entry_set(sb,1,state&~clean))!=0))goto fail;
		sb->dirty=true;
		if(unlikely((r=blk_flush(disk))!=0))goto fail;
	}
	if(unlikely(!(sb->root=zalloc(sizeof(*sb->root))))){r=ENOMEM;goto fail;}
	sb->root->sb=sb,sb->root->refs=1,sb->root->root=true;
	sb->root->directory=true,sb->root->attr=FAT_ATTR_DIRECTORY;
	sb->root->ino=1,sb->next_ino=2;
	sb->root->start=root_cluster;
	sb->root->next=sb->nodes,sb->nodes=sb->root;
	fs->userdata=sb;
	mutex_lock(&sb->lock);
	fat_attach(root,sb->root);
	mutex_unlock(&sb->lock);
	log_info("mounted FAT%u volume: %u sectors, %u bytes/sector, %u sectors/cluster%s",
		(unsigned)sb->kind,total,bps,spc,sb->read_only?", read-only":"");
	return 0;
fail:
	if(sb->claimed)blk_release(sb->disk,fs);
	free(sb);
	return r;
}

static int fat_umount_cb(filesystem*fs){
	fat_super*sb;
	int r=0,flush;
	if(unlikely(!fs||!(sb=fs->userdata)))RET(EINVAL);
	fs->userdata=NULL;
	mutex_lock(&sb->lock);
	if(!sb->read_only)r=blk_flush(sb->disk);
	if(!r&&sb->dirty&&!sb->was_dirty&&!sb->read_only){
		uint32_t state,clean=sb->kind==FAT_KIND_16?0x8000:0x08000000;
		if((r=fat_entry_get(sb,1,&state))==0)
			r=fat_entry_set(sb,1,state|clean);
		if(!r&&(flush=blk_flush(sb->disk))!=0)r=flush;
	}
	fat_node_unref_locked(sb->root);
	if(sb->nodes){
		fat_node*n=sb->nodes;
		while(n){fat_node*next=n->next;free(n);n=next;}
	}
	mutex_unlock(&sb->lock);
	if(sb->claimed)blk_release(sb->disk,fs);
	free(sb);
	return r;
}

int fat_mount(file*at,gendisk*disk,const char*name,filesystem**out){
	if(unlikely(!disk))RET(EINVAL);
	return filesystem_mount(at,"fat",name?:disk->name,disk,out);
}

/* Callbacks are installed in driver.c without exporting implementation detail. */
int fat_super_mount(filesystem*fs,file*root){return fat_mount_cb(fs,root);}
int fat_super_umount(filesystem*fs){return fat_umount_cb(fs);}
