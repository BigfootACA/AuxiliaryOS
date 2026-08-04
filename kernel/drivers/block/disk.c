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
#include<kernel/block.h>
#include<kernel/log.h>
#include<kernel/vma.h>

static int disk_open(file*fo,void*data){
	gendisk*d=data;
	if(unlikely(!fo||!d))RET(EINVAL);
	if(unlikely((fo->flags&FILE_WRITE)&&d->read_only))RET(EROFS);
	if(unlikely((fo->flags&FILE_WRITE)&&blk_claimed(d)))RET(EBUSY);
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

static int disk_io(file*fo,void*buff,size_t len,size_t*done,bool write){
	gendisk*d=fo?fo->private:NULL;
	size_t disk_size,total=0,chunk,off;
	unsigned block;
	char*bounce;
	int r=0;
	if(unlikely(!d||!buff||!done||fo->pos<0))RET(EINVAL);
	*done=0;
	if(unlikely((r=disk_get_size(fo,&disk_size))!=0))RET(r);
	if((size_t)fo->pos>=disk_size||len==0)return 0;
	len=MIN(len,disk_size-(size_t)fo->pos);
	block=d->logical_block_size?:BLOCK_SECTOR_SIZE;
	if(unlikely(!(bounce=malloc(block))))RET(ENOMEM);
	while(total<len){
		uint64_t pos=(uint64_t)fo->pos+total;
		sector_t sector;
		off=(size_t)(pos%block);
		sector=(pos-off)/BLOCK_SECTOR_SIZE;
		chunk=MIN(len-total,(size_t)block-off);
		if(off||chunk<block){
			if(unlikely((r=blk_read(d,sector,bounce,block))!=0))break;
			if(write){
				memcpy(bounce+off,(char*)buff+total,chunk);
				r=blk_write(d,sector,bounce,block);
			}else memcpy((char*)buff+total,bounce+off,chunk);
		}else if(write)r=blk_write(d,sector,(char*)buff+total,chunk);
		else r=blk_read(d,sector,(char*)buff+total,chunk);
		if(unlikely(r!=0))break;
		total+=chunk;
	}
	free(bounce);
	fo->pos+=(off_t)total;
	*done=total;
	return r;
}

static int disk_read(file*fo,void*buff,size_t len,size_t*done){
	return disk_io(fo,buff,len,done,false);
}

static int disk_write(file*fo,const void*buff,size_t len,size_t*done){
	gendisk*d=fo?fo->private:NULL;
	if(unlikely(d&&d->read_only))RET(EROFS);
	if(unlikely(d&&blk_claimed(d)))RET(EBUSY);
	return disk_io(fo,(void*)buff,len,done,true);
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
			setting=d->read_only;
			return mm_copy_to_user(mm,value,&setting,sizeof(setting));
		case BLKROSET:
			if(unlikely(blk_claimed(d)))RET(EBUSY);
			if(mm_copy_from_user(mm,&setting,value,sizeof(setting))!=0)RET(EFAULT);
			d->read_only=setting!=0;
			return 0;
		case BLKSSZGET:
			setting=d->logical_block_size?:BLOCK_SECTOR_SIZE;
			return mm_copy_to_user(mm,value,&setting,sizeof(setting));
		case BLKGETSIZE64:
			if(unlikely(d->capacity>UINT64_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
			size=d->capacity*BLOCK_SECTOR_SIZE;
			return mm_copy_to_user(mm,value,&size,sizeof(size));
		default:RET(ENOTTY);
	}
}

static int disk_close(file*fo){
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
	.get_size=disk_get_size,
};

int add_disk(gendisk*d){
	int r,partition_result;
	if(unlikely(!d||!d->name[0]||strlen(d->name)>=FILE_NAME_MAX))RET(EINVAL);
	if(unlikely(!d->capacity||!d->queue||!d->ops||!d->ops->submit))RET(EINVAL);
	if(!d->logical_block_size)d->logical_block_size=BLOCK_SECTOR_SIZE;
	if(!d->parent)spinlock_init(&d->claim_lock);
	if(unlikely(d->logical_block_size<BLOCK_SECTOR_SIZE||d->logical_block_size%BLOCK_SECTOR_SIZE))RET(EINVAL);
	r=devfs_register(
		d->name,FILE_BLOCK,d->dev,
		S_IRUSR|S_IWUSR|S_IRGRP|S_IROTH,&disk_fops,d
	);
	/*
	 * Partition registration is best effort, just as it is on Linux: a
	 * usable whole-disk node must not disappear merely because sector zero
	 * has no valid partition table. Partitions call add_disk() recursively,
	 * and their parent pointer keeps them out of the parser.
	 */
	if(r==0&&!d->parent){
		partition_result=blk_parse_mbr(d);
		if(partition_result!=0&&partition_result!=ENOENT)
			log_debug("%s: partition scan failed: %s",d->name,
				strerror(partition_result));
	}
	return r;
}
