/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * SCSI direct-access block devices
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/spinlock.h>
#include<kernel/scsi.h>
#include"scsi-internal.h"

static spinlock disk_lock=spinlock_initiator;
static unsigned next_disk;

static void disk_name(char*name,size_t size,unsigned index){
	char suffix[4]={0};
	if(index<26)suffix[0]=(char)('a'+index);
	else{
		index-=26;
		suffix[0]=(char)('a'+index/26);
		suffix[1]=(char)('a'+index%26);
	}
	strlcpy(name,"sd",size);
	strlcat(name,suffix,size);
}

static void bio_copy(bio*b,size_t offset,void*buffer,size_t length,bool to_bio){
	uint8_t*buf=buffer;
	for(size_t i=0;i<b->vec_count&&length;i++){
		size_t take;
		if(offset>=b->vecs[i].len){
			offset-=b->vecs[i].len;
			continue;
		}
		take=MIN(length,b->vecs[i].len-offset);
		if(to_bio)memcpy((uint8_t*)b->vecs[i].data+offset,buf,take);
		else memcpy(buf,(uint8_t*)b->vecs[i].data+offset,take);
		buf+=take,length-=take,offset=0;
	}
}

static int scsi_disk_submit(gendisk*disk,bio*b){
	scsi_device*d=disk?disk->private:NULL;
	size_t offset=0,max_bytes,chunk;
	uint8_t*bounce=NULL;
	uint64_t ratio,lba;
	int r=0;
	if(unlikely(!d||!b||!d->online||!d->host->online)){r=ENODEV;goto out;}
	ratio=d->sector_size/BLOCK_SECTOR_SIZE;
	if(unlikely(!ratio||b->sector%ratio)){r=EINVAL;goto out;}
	if(unlikely(d->host->max_sectors>SIZE_MAX/BLOCK_SECTOR_SIZE)){
		r=EOVERFLOW;
		goto out;
	}
	max_bytes=(size_t)d->host->max_sectors*BLOCK_SECTOR_SIZE;
	max_bytes-=max_bytes%d->sector_size;
	if(unlikely(!max_bytes)){r=E2BIG;goto out;}
	if(unlikely(!(bounce=malloc(MIN(b->bytes,max_bytes))))){r=ENOMEM;goto out;}
	while(offset<b->bytes){
		uint32_t blocks;
		chunk=MIN(b->bytes-offset,max_bytes);
		blocks=(uint32_t)(chunk/d->sector_size);
		lba=b->sector/ratio+offset/d->sector_size;
		if(b->op==BIO_WRITE){
			bio_copy(b,offset,bounce,chunk,false);
			r=scsi_write_blocks(d,lba,blocks,bounce);
		}else{
			r=scsi_read_blocks(d,lba,blocks,bounce);
			if(!r)bio_copy(b,offset,bounce,chunk,true);
		}
		if(unlikely(r!=0))break;
		offset+=chunk;
	}
out:
	free(bounce);
	bio_endio(b,r);
	return 0;
}

static int scsi_disk_flush(gendisk*disk){
	scsi_device*d=disk?disk->private:NULL;
	if(unlikely(!d||!d->online||!d->host->online))RET(ENODEV);
	return scsi_synchronize_cache(d);
}

static const block_device_operations scsi_disk_ops={
	.submit=scsi_disk_submit,
	.flush=scsi_disk_flush,
};

int scsi_disk_add(scsi_device*d){
	unsigned index;
	uint64_t ratio;
	if(unlikely(!d||d->type!=SCSI_TYPE_DISK||!d->logical_blocks||
		!d->sector_size||d->sector_size%BLOCK_SECTOR_SIZE))RET(EINVAL);
	ratio=d->sector_size/BLOCK_SECTOR_SIZE;
	if(unlikely(d->logical_blocks>UINT64_MAX/ratio))RET(EOVERFLOW);
	spinlock_lock(&disk_lock);
	index=next_disk++;
	spinlock_unlock(&disk_lock);
	if(unlikely(index>=26+26*26||index>UINT_MAX/16))RET(ENOSPC);
	blk_queue_init(&d->queue);
	disk_name(d->disk.name,sizeof(d->disk.name),index);
	d->disk.dev=makedev(SCSI_DISK_MAJOR,index*16);
	d->disk.capacity=d->logical_blocks*ratio;
	d->disk.logical_block_size=d->sector_size;
	d->disk.read_only=d->write_protected;
	d->disk.queue=&d->queue,d->disk.ops=&scsi_disk_ops,d->disk.private=d;
	return add_disk(&d->disk);
}

void scsi_disk_offline(scsi_device*d){
	if(d)d->online=false;
}
