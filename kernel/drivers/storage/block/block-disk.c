/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Block device filesystem operations
 *
 */

#define TAG "block"
#include<kernel/storage/block.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/vma.h>
#include"block-registry-private.h"

static int disk_open(file*fo,void*data){
	gendisk*d=data;
	int r=0;
	if(unlikely(!fo||!d))RET(EINVAL);
	if(unlikely((fo->flags&FILE_WRITE)&&blk_disk_read_only(d)))RET(EROFS);
	if(unlikely((fo->flags&FILE_WRITE)&&blk_raw_write_protected(d)))RET(EBUSY);
	spinlock_lock(&d->lifetime_lock);
	if(unlikely(!d->registered||d->removing))r=ENODEV;
	else if(unlikely(d->openers==UINT_MAX))r=EOVERFLOW;
	else d->openers++;
	spinlock_unlock(&d->lifetime_lock);
	if(unlikely(r))return r;
	fo->private=d;
	fo->pos=0;
	return 0;
}

static int disk_get_size(file*fo,size_t*size){
	gendisk*d=fo?fo->private:NULL;
	if(unlikely(!d||!size))RET(EINVAL);
	if(unlikely(d->capacity>SIZE_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
	*size=(size_t)d->capacity*BLOCK_SECTOR_SIZE;
	return 0;
}

static int disk_io(
	file*fo,void*buff,size_t len,size_t*done,bool write,void*holder,
	off_t*pos
){
	gendisk*d=fo?fo->private:NULL;
	size_t disk_size,total=0,chunk,off;
	unsigned block;
	char*bounce;
	off_t start=file_io_offset(fo,pos);
	int r=0;
	if(unlikely(!d||!buff||!done||start<0))RET(EINVAL);
	*done=0;
	if(unlikely((r=disk_get_size(fo,&disk_size))!=0))RET(r);
	if((size_t)start>=disk_size||len==0)return 0;
	len=MIN(len,disk_size-(size_t)start);
	block=d->logical_block_size?:BLOCK_SECTOR_SIZE;
	if(unlikely(!(bounce=malloc(block))))RET(ENOMEM);
	while(total<len){
		uint64_t at=(uint64_t)start+total;
		sector_t sector;
		off=(size_t)(at%block);
		sector=(at-off)/BLOCK_SECTOR_SIZE;
		chunk=MIN(len-total,(size_t)block-off);
		if(off||chunk<block){
			if(unlikely((r=blk_read(d,sector,bounce,block))!=0))break;
			if(write){
				memcpy(bounce+off,(char*)buff+total,chunk);
				r=blk_write_owner(d,sector,bounce,block,holder);
			}else memcpy((char*)buff+total,bounce+off,chunk);
		}else if(write)r=blk_write_owner(d,sector,(char*)buff+total,chunk,holder);
		else r=blk_read(d,sector,(char*)buff+total,chunk);
		if(unlikely(r!=0))break;
		total+=chunk;
	}
	free(bounce);
	file_io_advance(fo,pos,total);
	*done=total;
	return r;
}

static int disk_read(file*fo,void*buff,size_t len,size_t*done,off_t*pos){
	return disk_io(fo,buff,len,done,false,NULL,pos);
}

static int disk_write(
	file*fo,const void*buff,size_t len,size_t*done,off_t*pos
){
	gendisk*d=fo?fo->private:NULL;
	unsigned char token;
	int r;
	if((r=blk_raw_write_begin(d,&token)))return r;
	r=disk_io(fo,(void*)buff,len,done,true,&token,pos);
	blk_raw_write_end(d,&token);
	return r;
}

static int disk_ioctl(
	file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result
){
	gendisk*d=fo?fo->private:NULL;
	uint64_t size;
	int setting;
	if(unlikely(!d||!mm||!result))RET(EINVAL);
	switch(action){
		case BLKROGET:
			setting=blk_disk_read_only(d);
			return mm_copy_to_user(mm,value,&setting,sizeof(setting));
		case BLKROSET:
			if(unlikely(blk_claimed(d)))RET(EBUSY);
			if(mm_copy_from_user(mm,&setting,value,sizeof(setting))!=0)RET(EFAULT);
			return blk_disk_set_read_only(d,setting!=0);
		case BLKSSZGET:
			setting=d->logical_block_size?:BLOCK_SECTOR_SIZE;
			return mm_copy_to_user(mm,value,&setting,sizeof(setting));
		case BLKGETSIZE64:
			if(unlikely(d->capacity>UINT64_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
			size=d->capacity*BLOCK_SECTOR_SIZE;
			return mm_copy_to_user(mm,value,&size,sizeof(size));
		case BLKGETDISKSEQ:
			size=blk_disk_sequence(d);
			return mm_copy_to_user(mm,value,&size,sizeof(size));
		default:RET(ENOTTY);
	}
}

static int disk_close(file*fo){
	gendisk*d=fo?fo->private:NULL;
	bool last=false;
	if(d){
		spinlock_lock(&d->lifetime_lock);
		WARN_ON(!d->openers);
		if(d->openers){
			d->openers--;
			last=!d->openers;
		}
		spinlock_unlock(&d->lifetime_lock);
	}
	if(last&&d->ops&&d->ops->release)d->ops->release(d);
	if(fo)fo->private=NULL;
	return 0;
}

static int disk_sync(file*fo){
	gendisk*d=fo?fo->private:NULL;
	if(unlikely(!d))RET(EINVAL);
	return blk_flush(d);
}

static const file_operations disk_fops={
	.open=disk_open,
	.close=disk_close,
	.read=disk_read,
	.write=disk_write,
	.ioctl=disk_ioctl,
	.sync=disk_sync,
	.positional_io=true,
	.get_size=disk_get_size,
};

blk_disk_identity*blk_disk_identity_get(gendisk*disk){
	if(unlikely(!disk))return NULL;
	if(!disk->identity)disk->identity=zalloc(sizeof(*disk->identity));
	return disk->identity;
}

void blk_disk_identity_put(gendisk*disk){
	if(unlikely(!disk||disk->parent))return;
	free(disk->identity);
	disk->identity=NULL;
}

int add_disk(gendisk*d){
	int r,partition_result;
	if(unlikely(!d||!d->name[0]||strlen(d->name)>=FILE_NAME_MAX))RET(EINVAL);
	if(unlikely(d->registered||d->registry_registered))RET(EEXIST);
	if(unlikely(!d->capacity||!d->queue||!d->ops||!d->ops->submit))RET(EINVAL);
	if(!d->logical_block_size)d->logical_block_size=BLOCK_SECTOR_SIZE;
	if(unlikely(d->logical_block_size<BLOCK_SECTOR_SIZE||d->logical_block_size%BLOCK_SECTOR_SIZE))RET(EINVAL);
	if(d->capacity%(d->logical_block_size/BLOCK_SECTOR_SIZE))RET(EINVAL);
	if(d->physical_block_size&&d->physical_block_size%d->logical_block_size)RET(EINVAL);
	if(d->io_align>1&&(d->io_align&(d->io_align-1)))RET(EINVAL);
	if(!d->parent){
		spinlock_init(&d->claim_lock);
		mutex_init(&d->raw_io_lock,"block-raw-io");
		d->raw_owner=NULL;
	}
	spinlock_init(&d->lifetime_lock);
	d->probe_users=0,d->probe_stopped=false;
	completion_init(&d->probe_idle,"block-probe-idle");
	d->hardware_read_only|=d->read_only;
	d->openers=0,d->in_flight=0,d->removing=false,d->remove_active=false;
	r=devfs_register(
		d->name,FILE_BLOCK,d->dev,
		S_IRUSR|S_IWUSR|S_IRGRP|S_IROTH,&disk_fops,d
	);
	if(unlikely(r!=0)){
		return r;
	}
	r=blk_registry_publish(d);
	if(unlikely(r!=0)){
		(void)devfs_unregister(d->name,FILE_BLOCK,d->dev);
		return r;
	}
	/*
	 * Partition registration is best effort, just as it is on Linux: a
	 * usable whole-disk node must not disappear merely because sector zero
	 * has no valid partition table. Partitions call add_disk() recursively,
	 * and their parent pointer keeps them out of the parser.
	 */
	if(r==0&&!d->parent&&!d->no_partition_scan){
		partition_result=blk_parse_partitions(d);
		if(partition_result!=0&&partition_result!=ENOENT)
			log_debug("%s: partition scan failed: %s",d->name,strerror(partition_result));
	}
	return r;
}

int del_disk(gendisk*d){
	bool unpublish=false;
	int first_error=0,r=0;
	if(unlikely(!d))RET(EINVAL);
	spinlock_lock(&d->lifetime_lock);
	if(d->remove_active){
		spinlock_unlock(&d->lifetime_lock);
		RET(EBUSY);
	}
	d->remove_active=true;
	spinlock_unlock(&d->lifetime_lock);
	blk_disk_probe_stop(d);
	/* A volume URL access left mounted holds a claim; removal ends it. */
	file_url_forget_disk(d);
	spinlock_lock(&d->lifetime_lock);
	if(d->registered&&(d->openers||d->in_flight||blk_claimed(d))){
		d->probe_stopped=false;
		completion_reinit(&d->probe_idle);
		d->remove_active=false;
		spinlock_unlock(&d->lifetime_lock);
		blk_disk_notify_policy_change(d);
		RET(EBUSY);
	}
	if(d->registered){
		d->removing=true;
		unpublish=true;
	}
	spinlock_unlock(&d->lifetime_lock);
	/* Partitions own independent devfs entries and lifetime counters. */
	for(unsigned i=0;i<BLOCK_MAX_PARTITIONS;i++){
		gendisk*p=d->partitions[i];
		if(!p)continue;
		r=del_disk(p);
		if(!r){
			d->partitions[i]=NULL;
			free(p);
		}
		else if(!first_error)first_error=r;
	}
	if(unpublish){
		r=devfs_unregister(d->name,FILE_BLOCK,d->dev);
		spinlock_lock(&d->lifetime_lock);
		if(!r)d->registered=false;
		else if(r!=EBUSY)d->removing=false;
		spinlock_unlock(&d->lifetime_lock);
		if(r){
			spinlock_lock(&d->lifetime_lock);
			d->remove_active=false;
			spinlock_unlock(&d->lifetime_lock);
			if(first_error)return first_error;
			return r;
		}
	}
	spinlock_lock(&d->lifetime_lock);
	if(!d->registered&&d->removing){
		if(d->openers||d->in_flight)r=EBUSY;
		else d->removing=false,r=0;
	}else if(d->registered&&d->removing)r=EBUSY;
	else if(!d->registered)r=0;
	d->remove_active=false;
	spinlock_unlock(&d->lifetime_lock);
	if(!r)blk_registry_remove(d);
	if(!r&&!first_error)blk_disk_identity_put(d);
	if(first_error)return first_error;
	return r;
}
