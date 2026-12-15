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
	if(sb->buffers.disk&&sb->buffers.diskseq!=blk_disk_sequence(sb->disk))RET(ESTALE);
	if(sb->media_generation&&sb->media_generation!=blk_disk_media_generation(sb->disk))RET(ESTALE);
	return 0;
}

void fat_io_error(fat_super*sb,int r){
	if(!sb||!r)return;
	if(r==ECANCELED&&sb->test_crash){
		fat_mark_crashed(sb);
		return;
	}
	if(sb->read_only)return;
	sb->read_only=true;
	sb->failed=true;
	sb->last_error=r;
	log_warn(
		"FAT I/O error: %s; volume is read-only and remains dirty",
		strerror(r)
	);
}

void fat_mark_crashed(fat_super*sb){
	if(!sb)return;
	if(sb->crashed)return;
	sb->read_only=true;
	sb->crashed=true;
	sb->last_error=ECANCELED;
	log_warn(
		"FAT I/O canceled: %s; volume is read-only and remains dirty",
		strerror(ECANCELED)
	);
}

int fat_flush_media(fat_super*sb){
	int r;
	if((r=fat_check_media(sb)))return r;
	if(sb->crashed)RET(ECANCELED);
	if(sb->failed)RET(EIO);
	if((r=sync_mapping_buffers(&sb->buffers)))return r;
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
		if(!inside&&!write&&(chunk=(len-done)/block*block)){
			r=raw_transfer(sb,base/BLOCK_SECTOR_SIZE,(uint8_t*)data+done,chunk,write);
		}else{
			chunk=MIN(len-done,(size_t)block-inside);
			if(write&&sb->buffers.disk&&bdev_has_buffers(sb->disk)){
				r=mbuf_write(sb->disk,sb->media_generation,off+done,(uint8_t*)data+done,chunk,sb,NULL,false,NULL);
				if(r)break;
				done+=chunk;
				continue;
			}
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

static int fat_raw_write_inner(
	fat_super*sb,uint64_t off,const void*data,size_t len,bool recovery
){
	uint8_t*old=NULL;
	bool attempted=false;
	int r,restore=0;
	if(unlikely(sb&&sb->crashed))RET(ECANCELED);
	if(unlikely(sb&&sb->read_only&&!recovery&&!sb->recovery_depth))RET(EROFS);
	if(!len)return 0;
	if(unlikely(!(old=malloc(len)))){
		fat_io_error(sb,ENOMEM);
		RET(ENOMEM);
	}
	if((r=raw_io(sb,off,old,len,false))==0){
		attempted=true;
		r=raw_io(sb,off,(void*)data,len,true);
	}
	if(r){
		if(r==ECANCELED&&sb&&sb->test_crash){
			fat_mark_crashed(sb);
			free(old);
			RET(r);
		}
		if(attempted)restore=raw_io(sb,off,old,len,true);
		fat_io_error(sb,r);
		if(restore)log_error("FAT raw write rollback failed at offset %llu",(unsigned long long)off);
	}else if(sb){
		sb->dir_window_valid=false;
		sb->dir_version++;
	}
	free(old);
	return r;
}

int fat_raw_write(fat_super*sb,uint64_t off,const void*data,size_t len){
	return fat_raw_write_inner(sb,off,data,len,false);
}

int fat_raw_write_recovery(fat_super*sb,uint64_t off,const void*data,size_t len){
	return fat_raw_write_inner(sb,off,data,len,true);
}

int fat_meta_read(fat_super*sb,uint64_t off,void*data,size_t len){
	if(!sb->buffers.disk||!bdev_has_buffers(sb->disk))return fat_raw_read(sb,off,data,len);
	int r=fat_check_media(sb);
	if(r)return r;
	return mbuf_read(sb->disk,sb->media_generation,off,data,len,NULL);
}

int fat_meta_write(fat_super*sb,uint64_t off,const void*data,size_t len){
	if(sb->read_only)return EROFS;
	if(!sb->buffers.disk||!bdev_has_buffers(sb->disk))return fat_raw_write(sb,off,data,len);
	int r=fat_check_media(sb);
	if(r)return r;
	r=mbuf_write(sb->disk,sb->media_generation,off,data,len,sb,&sb->buffers,false,NULL);
	if(!r)sb->dir_window_valid=false,sb->dir_version++;
	return r;
}

static uint64_t entry_offset(fat_super*sb,uint32_t cluster){
	if(sb->kind==FAT_KIND_12)return cluster+(cluster/2);
	if(sb->kind==FAT_KIND_16)return (uint64_t)cluster*2;
	return (uint64_t)cluster*4;
}

static unsigned fat_io_block_size(fat_super*sb){
	unsigned block=sb&&sb->disk?sb->disk->logical_block_size:0;
	return block>=BLOCK_SECTOR_SIZE?block:BLOCK_SECTOR_SIZE;
}

static bool fat_split_at(fat_super*sb,uint64_t off){
	unsigned block=fat_io_block_size(sb);
	return (off%block)==block-1U;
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
	if(unlikely((r=fat_meta_read(sb,off,raw,len))!=0))RET(r);
	if(sb->kind==FAT_KIND_12){
		uint32_t v=fat_get_le16(raw);
		*value=(cluster&1)?v>>4:v&0x0fff;
	}else if(sb->kind==FAT_KIND_16)*value=fat_get_le16(raw);
	else *value=fat_get_le32(raw)&0x0fffffff;
	return 0;
}

int fat_entry_set(fat_super*sb,uint32_t cluster,uint32_t value){
	uint8_t old_raw[4][4],raw[4];
	unsigned touched[4],touched_count=0;
	uint64_t rel,off;
	uint32_t old,v;
	size_t len;
	unsigned copy,i;
	bool rollback_failed=false;
	int r;
	if(unlikely(!sb||cluster>sb->max_cluster))RET(EINVAL);
	if(unlikely(sb->crashed))RET(ECANCELED);
	if(unlikely(sb->read_only&&!sb->recovery_depth))RET(EROFS);
	rel=entry_offset(sb,cluster);
	len=sb->kind==FAT_KIND_32?4:2;
	for(copy=0;copy<sb->fat_count;copy++){
		if(!sb->mirror_fats&&copy!=sb->active_fat)continue;
		off=((uint64_t)sb->first_fat_sector+
			(uint64_t)copy*sb->sectors_per_fat)*sb->bytes_per_sector+rel;
		if(unlikely((r=fat_meta_read(sb,off,old_raw[copy],len))!=0)){
			if(r==ECANCELED&&sb->test_crash){
				fat_mark_crashed(sb);
				RET(r);
			}
			goto rollback;
		}
		memcpy(raw,old_raw[copy],len);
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
		if(sb->kind==FAT_KIND_12&&fat_split_at(sb,off)){
			r=fat_raw_write(sb,off,raw,1);
			if(!r)r=fat_raw_write(sb,off+1,raw+1,1);
			if(unlikely(r)){
				if(r==ECANCELED&&sb->test_crash){
					fat_mark_crashed(sb);
					RET(r);
				}
				fat_io_error(sb,r);
				RET(r);
			}
			continue;
		}
		touched[touched_count++]=copy;
		if(unlikely((r=fat_meta_write(sb,off,raw,len))!=0)){
			if(r==ECANCELED&&sb->test_crash){
				fat_mark_crashed(sb);
				RET(r);
			}
			goto rollback;
		}
	}
	sb->chains++;
	return 0;
rollback:
	if(r==ECANCELED&&sb->test_crash){
		fat_mark_crashed(sb);
		RET(r);
	}
	for(i=0;i<touched_count;i++){
		copy=touched[i];
		off=((uint64_t)sb->first_fat_sector+
			(uint64_t)copy*sb->sectors_per_fat)*sb->bytes_per_sector+rel;
		if(fat_raw_write_recovery(sb,off,old_raw[copy],len)!=0)rollback_failed=true;
	}
	if(rollback_failed){
		sb->error_seen=true;
	}
	fat_io_error(sb,r);
	if(rollback_failed)log_error("FAT mirror rollback failed for cluster %u",cluster);
	RET(r);
}

static uint32_t fat_clean_bit(fat_super*sb){
	if(sb->kind==FAT_KIND_16)return 0x8000U;
	if(sb->kind==FAT_KIND_32)return 0x08000000U;
	return 0;
}

int fat_state_mark(fat_super*sb,bool dirty){
	uint8_t boot[BLOCK_SECTOR_SIZE],backup[BLOCK_SECTOR_SIZE];
	unsigned off;
	uint32_t clean;
	uint64_t backup_off;
	bool primary,secondary=false;
	int r;
	if(unlikely(!sb))RET(EINVAL);
	if(unlikely((r=fat_raw_read(sb,0,boot,sizeof(boot)))!=0))RET(r);
	off=fat_boot_state_offset(sb->kind);
	primary=boot[510]==0x55&&boot[511]==0xaa&&
		fat_boot_state_valid(boot,sb->kind);
	if(sb->kind==FAT_KIND_32&&sb->backup_boot){
		backup_off=(uint64_t)sb->backup_boot*sb->bytes_per_sector;
		if((r=fat_raw_read(sb,backup_off,backup,sizeof(backup)))!=0)return r;
		secondary=backup[510]==0x55&&backup[511]==0xaa&&
			fat_boot_state_valid(backup,sb->kind);
	}
	clean=fat_clean_bit(sb);
	if(dirty){
		if(primary){
			boot[off]|=1;
			if((r=fat_raw_write(sb,0,boot,sizeof(boot)))!=0)return r;
		}
		if(secondary){
			backup[off]|=1;
			if((r=fat_raw_write(sb,backup_off,backup,sizeof(backup)))!=0)return r;
		}
		if(clean){
			uint32_t value,want;
			if((r=fat_entry_get(sb,1,&value))!=0)return r;
			want=value&~clean;
			if(want!=value&&(r=fat_entry_set(sb,1,want))!=0)return r;
		}
		return 0;
	}
	if(clean){
		uint32_t value,want;
		if((r=fat_entry_get(sb,1,&value))!=0)return r;
		want=value|clean;
		if(want!=value&&(r=fat_entry_set(sb,1,want))!=0)return r;
	}
	if(secondary){
		backup[off]&=(uint8_t)~1;
		if((r=fat_raw_write(sb,backup_off,backup,sizeof(backup)))!=0)return r;
	}
	if(primary){
		boot[off]&=(uint8_t)~1;
		if((r=fat_raw_write(sb,0,boot,sizeof(boot)))!=0)return r;
	}
	return 0;
}

/*
 * A FAT12 entry at a block boundary is published low byte first.  If the
 * first sector write lands but the second does not, the active copy has a
 * plausible in-range link while the untouched mirror still holds the old
 * value.  Reconcile that split entry before the chunk mirror copy overwrites
 * the intact copy, rolling back when only the low byte differs and otherwise
 * trusting the completed active copy.
 */
static int fat_mirror_reconcile_split(fat_super*sb){
	uint8_t raw[4][2],want[2];
	uint64_t active_base,rel,off;
	unsigned active=sb->active_fat,copy,source;
	bool low_only,match,same;
	uint32_t cluster;
	int r=0;
	if(sb->kind!=FAT_KIND_12||sb->fat_count<2)return 0;
	active_base=((uint64_t)sb->first_fat_sector+
		(uint64_t)active*sb->sectors_per_fat)*sb->bytes_per_sector;
	for(cluster=2;cluster<=sb->max_cluster;cluster++){
		rel=entry_offset(sb,cluster);
		off=active_base+rel;
		if(!fat_split_at(sb,off))continue;
		for(copy=0;copy<sb->fat_count;copy++){
			uint64_t copy_off=((uint64_t)sb->first_fat_sector+
				(uint64_t)copy*sb->sectors_per_fat)*
				sb->bytes_per_sector+rel;
			if((r=fat_raw_read(sb,copy_off,raw[copy],2))!=0)return r;
		}
		same=true;
		for(copy=0;copy<sb->fat_count;copy++)if(
			memcmp(raw[copy],raw[active],2)!=0
		){
			same=false;
			break;
		}
		if(same)continue;
		match=false;
		low_only=true;
		for(copy=0;copy<sb->fat_count;copy++){
			if(copy==active||!memcmp(raw[copy],raw[active],2))continue;
			if(
				raw[copy][1]!=raw[active][1]||
				raw[copy][0]==raw[active][0]
			)low_only=false;
		}
		for(copy=0;copy<sb->fat_count;copy++)
			if(copy!=active&&!memcmp(raw[copy],raw[active],2))match=true;
		source=active?0:1;
		if(!match&&low_only)memcpy(want,raw[source],2);
		else memcpy(want,raw[active],2);
		for(copy=0;copy<sb->fat_count;copy++){
			uint64_t copy_off;
			if(!memcmp(raw[copy],want,2))continue;
			copy_off=((uint64_t)sb->first_fat_sector+
				(uint64_t)copy*sb->sectors_per_fat)*
				sb->bytes_per_sector+rel;
			if(want[0]!=raw[copy][0]&&
				(r=fat_raw_write(sb,copy_off,want,1))!=0)return r;
			if(want[1]!=raw[copy][1]&&
				(r=fat_raw_write(sb,copy_off+1,want+1,1))!=0)return r;
		}
	}
	return 0;
}

static int fat_mirror_check(fat_super*sb,bool repair){
	uint8_t*buffer;
	uint64_t active,size,off,rel;
	size_t chunk=16384,n;
	unsigned copy;
	int r=0;
	if(unlikely(!sb))RET(EINVAL);
	if(!sb->mirror_fats||sb->fat_count<2)return 0;
	if(repair&&sb->read_only)return EROFS;
	size=(uint64_t)sb->sectors_per_fat*sb->bytes_per_sector;
	if(!size)RET(EINVAL);
	if(unlikely(!(buffer=malloc(2U*chunk))))RET(ENOMEM);
	active=((uint64_t)sb->first_fat_sector+
		(uint64_t)sb->active_fat*sb->sectors_per_fat)*sb->bytes_per_sector;
	if(repair&&(r=fat_mirror_reconcile_split(sb))!=0){
		free(buffer);
		return r;
	}
	for(copy=0;copy<sb->fat_count&&!r;copy++){
		if(copy==sb->active_fat)continue;
		off=((uint64_t)sb->first_fat_sector+
			(uint64_t)copy*sb->sectors_per_fat)*sb->bytes_per_sector;
		for(rel=0;rel<size;rel+=n){
			n=MIN((uint64_t)chunk,size-rel);
			if(unlikely((r=fat_raw_read(sb,active+rel,buffer,n))!=0))break;
			r=fat_raw_read(sb,off+rel,buffer+chunk,n);
			if(!r&&memcmp(buffer,buffer+chunk,n)){
				if(repair)r=fat_raw_write(sb,off+rel,buffer,n);
				else r=EUCLEAN;
			}
			if(r)break;
		}
	}
	free(buffer);
	return r;
}

int fat_mirror_repair(fat_super*sb){
	return fat_mirror_check(sb,true);
}

int fat_mirror_validate(fat_super*sb){
	return fat_mirror_check(sb,false);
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
	if(unlikely((r=fat_meta_read(sb,off,sector,sizeof(sector)))!=0))RET(r);
	if(
		fat_get_le32(sector)!=0x41615252||
		fat_get_le32(sector+484)!=0x61417272||
		fat_get_le32(sector+508)!=0xaa550000
	)return 0;
	fat_put_le32(sector+488,sb->free_count_recounted?sb->free_clusters:0xffffffffU);
	fat_put_le32(sector+492,sb->free_hint);
	return fat_meta_write(sb,off,sector,sizeof(sector));
}

int fat_recount_free(fat_super*sb,uint32_t*free_count){
	uint32_t cluster,value,count=0;
	uint64_t table_start,table_size,end,entry;
	uint8_t*buffer=NULL;
	size_t buffer_size;
	int r=0;
	if(unlikely(!sb||!free_count))RET(EINVAL);
	if(sb->kind!=FAT_KIND_32){
		uint8_t*cache=malloc(16384);
		uint64_t table_start=((uint64_t)sb->first_fat_sector+
			(uint64_t)sb->active_fat*sb->sectors_per_fat)*sb->bytes_per_sector;
		uint64_t table_size=(uint64_t)sb->sectors_per_fat*sb->bytes_per_sector;
		uint64_t cache_base=0;
		size_t cache_len=0;
		bool cache_valid=false;
		if(!cache)RET(ENOMEM);
		for(cluster=2;cluster<=sb->max_cluster;cluster++){
			uint64_t rel=entry_offset(sb,cluster);
			uint8_t raw[2];
			if(unlikely(rel+2U>table_size)){r=EIO;break;}
			if(!cache_valid||rel<cache_base||rel+2U>cache_base+cache_len){
				cache_base=(rel/16384U)*16384U;
				cache_len=MIN((uint64_t)16384U,table_size-cache_base);
				if((r=fat_raw_read(sb,table_start+cache_base,cache,cache_len)))break;
				cache_valid=true;
			}
			if(rel+2U<=cache_base+cache_len){
				memcpy(raw,cache+rel-cache_base,2);
				if(sb->kind==FAT_KIND_16)value=fat_get_le16(raw);
				else{
					uint32_t packed=fat_get_le16(raw);
					value=(cluster&1)?packed>>4:packed&0x0fff;
				}
			}else if((r=fat_entry_get(sb,cluster,&value))!=0)break;
			if(!value)count++;
		}
		free(cache);
		if(r)return r;
		*free_count=count;
		return 0;
	}
	table_start=((uint64_t)sb->first_fat_sector+
		(uint64_t)sb->active_fat*sb->sectors_per_fat)*sb->bytes_per_sector;
	table_size=(uint64_t)sb->sectors_per_fat*sb->bytes_per_sector;
	end=MIN((uint64_t)(sb->max_cluster+1U)*4U,table_size);
	buffer_size=MIN((uint64_t)16384U,table_size-8U);
	if(unlikely(buffer_size<4U))RET(EIO);
	if(unlikely(!(buffer=malloc(buffer_size))))RET(ENOMEM);
	for(entry=8;entry+4U<=end;entry+=(uint64_t)buffer_size){
		size_t want=MIN((uint64_t)buffer_size,end-entry)&~(size_t)3U;
		size_t at;
		if(!want)break;
		if(unlikely((r=fat_raw_read(sb,table_start+entry,buffer,want))!=0))break;
		for(at=0;at<want;at+=4U)
			if((fat_get_le32(buffer+at)&0x0fffffffU)==0)count++;
	}
	free(buffer);
	if(r)return r;
	*free_count=count;
	return 0;
}

int fat_cluster_alloc(fat_super*sb,uint32_t*cluster){
	uint32_t cur,start,value;
	int r;
	if(unlikely(!sb||!cluster))RET(EINVAL);
	if(unlikely(sb->crashed))RET(ECANCELED);
	if(unlikely(sb->read_only&&!sb->recovery_depth))RET(EROFS);
	start=fat_cluster_valid(sb,sb->free_hint)?sb->free_hint:2;
	cur=start;
	do{
		if(unlikely((r=fat_entry_get(sb,cur,&value))!=0))RET(r);
		if(value==0){
			if(unlikely((r=fat_entry_set(sb,cur,fat_eoc(sb)))!=0))RET(r);
			if(unlikely((r=fat_zero_cluster(sb,cur))!=0)){
				int free_r;
				sb->recovery_depth++;
				free_r=fat_entry_set(sb,cur,0);
				sb->recovery_depth--;
				if(free_r)fat_io_error(sb,free_r);
				fat_io_error(sb,r);
				RET(r);
			}
			sb->free_hint=cur==sb->max_cluster?2:cur+1;
			if(sb->free_count_valid&&sb->free_clusters)sb->free_clusters--;
			*cluster=cur;
			return 0;
		}
		cur=cur==sb->max_cluster?2:cur+1;
	}while(cur!=start);
	RET(ENOSPC);
}

int fat_chain_free(fat_super*sb,uint32_t start){
	uint32_t cur=start,next;
	unsigned walked=0,freed=0;
	int first=0,r;
	if(!start)return 0;
	if(unlikely(!fat_cluster_valid(sb,start)))RET(EIO);
	if((r=fat_flush_media(sb)))return r;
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
		freed++;
		if(fat_value_eoc(sb,next))break;
		if(fat_value_bad(sb,next)||fat_value_reserved(sb,next)||!fat_cluster_valid(sb,next)){
			if(!first)first=EIO;
			break;
		}
		cur=next;
	}
	if(start<sb->free_hint)sb->free_hint=start;
	if(sb->free_count_valid){
		if(UINT32_MAX-sb->free_clusters<freed)sb->free_clusters=UINT32_MAX;
		else sb->free_clusters+=freed;
	}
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
	if(unlikely(sb->read_only&&!sb->recovery_depth))RET(EROFS);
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
		if(first_new){
			sb->recovery_depth++;
			fat_chain_free(sb,first_new);
			sb->recovery_depth--;
		}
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

int fat_node_unref_locked(fat_node*node){
	int r=0;
	if(!node||!node->refs||--node->refs)return 0;
	/*
	 * Keep live directory entries cached for the lifetime of the mount.  FAT
	 * has no persistent inode number, so dropping the cache entry here would
	 * assign a different st_ino on the next lookup of the same file.
	 */
	if(!node->unlinked&&!node->root)return 0;
	node_unlink_cache(node);
	if(node->unlinked&&node->start){
		r=fat_chain_free(node->sb,node->start);
		if(r)fat_io_error(node->sb,r);
	}
	free(node);
	return r;
}

fat_node*fat_node_get_locked(fat_super*sb,const fat_dirent*de){
	fat_node*n=node_find_location(sb,de->parent_cluster,de->index);
	if(n)return fat_node_ref(n);
	if(unlikely(!node_index_grow(sb)))return NULL;
	if(unlikely(!(n=zalloc(sizeof(*n)))))return NULL;
	n->sb=sb,n->refs=1,n->attr=de->attr;
	memcpy(n->short_name,de->short_name,sizeof(n->short_name));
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
	fo->mode=fat_node_mode(node);
}
