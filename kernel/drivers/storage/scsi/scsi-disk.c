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
#include<kernel/core/spinlock.h>
#include<kernel/storage/scsi.h>
#include"scsi-internal.h"

#define SCSI_ROM_MAJOR 11U
#define SCSI_MINOR_STRIDE (BLOCK_LEGACY_PARTITIONS + 1U)

static spinlock disk_lock=spinlock_initiator;
static unsigned next_disk;
static unsigned next_rom;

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

static void rom_name(char*name,size_t size,unsigned index){
	char suffix[8];
	size_t at=sizeof(suffix)-1;
	suffix[at]=0;
	do suffix[--at]=(char)('0'+index%10U),index/=10U; while(index);
	strlcpy(name,"sr",size);
	strlcat(name,suffix+at,size);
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
	bio_crypt_ctx crypt_ctx;
	uint8_t*bounce=NULL;
	uint64_t ratio,lba;
	int r=0;
	if(unlikely(!d||!b||!d->online||!d->host->online)){
		r=ENODEV;
		goto out;
	}
	if(unlikely(b->op==BIO_WRITE&&d->disk.read_only)){
		r=EROFS;
		goto out;
	}
	ratio=d->sector_size/BLOCK_SECTOR_SIZE;
	if(unlikely(!ratio||b->sector%ratio)){
		r=EINVAL;
		goto out;
	}
	if(unlikely(d->host->max_sectors>SIZE_MAX/BLOCK_SECTOR_SIZE)){
		r=EOVERFLOW;
		goto out;
	}
	max_bytes=(size_t)d->host->max_sectors*BLOCK_SECTOR_SIZE;
	max_bytes-=max_bytes%d->sector_size;
	if(b->crypt_ctx){
		unsigned unit=b->crypt_ctx->bc_key->crypto_cfg.data_unit_size;
		unsigned align;
		if(unlikely(unit%d->sector_size&&d->sector_size%unit)){
			r=EINVAL;
			goto out;
		}
		align=MAX(unit,d->sector_size);
		max_bytes-=max_bytes%align;
	}
	if(unlikely(!max_bytes)){
		r=E2BIG;
		goto out;
	}
	if(unlikely(!(bounce=malloc(MIN(b->bytes,max_bytes))))){
		r=ENOMEM;
		goto out;
	}
	while(offset<b->bytes){
		uint32_t blocks;
		chunk=MIN(b->bytes-offset,max_bytes);
		blocks=(uint32_t)(chunk/d->sector_size);
		lba=b->sector/ratio+offset/d->sector_size;
		if(b->crypt_ctx){
			crypt_ctx=*b->crypt_ctx;
			if(unlikely((r=bio_crypt_ctx_advance(&crypt_ctx,offset))!=0))break;
		}
		if(b->op==BIO_WRITE){
			bio_copy(b,offset,bounce,chunk,false);
			r=scsi_write_blocks_crypt(d,lba,blocks,bounce,b->crypt_ctx?&crypt_ctx:NULL,b->crypt_keyslot);
		}else{
			r=scsi_read_blocks_crypt(d,lba,blocks,bounce,b->crypt_ctx?&crypt_ctx:NULL,b->crypt_keyslot);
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
	unsigned int index, *next_index;
	uint64_t ratio;
	if(unlikely(!d||(d->type!=SCSI_TYPE_DISK&&d->type!=SCSI_TYPE_ROM)||
		!d->logical_blocks||!d->sector_size||d->sector_size%BLOCK_SECTOR_SIZE))RET(EINVAL);
	if (d->disk.registered || d->disk.registry_registered)
		RET(EEXIST);
	ratio=d->sector_size/BLOCK_SECTOR_SIZE;
	if(unlikely(d->logical_blocks>UINT64_MAX/ratio))RET(EOVERFLOW);
	spinlock_lock(&disk_lock);
	next_index = d->type == SCSI_TYPE_ROM ? &next_rom : &next_disk;
	if (unlikely(*next_index >= 26U + 26U * 26U)) {
		spinlock_unlock(&disk_lock);
		RET(ENOSPC);
	}
	index = (*next_index)++;
	spinlock_unlock(&disk_lock);
	blk_queue_init(&d->queue);
	d->queue.crypto_profile=d->host?d->host->crypto_profile:NULL;
	if(d->type==SCSI_TYPE_ROM)rom_name(d->disk.name,sizeof(d->disk.name),index);
	else disk_name(d->disk.name,sizeof(d->disk.name),index);
	d->disk.dev = makedev(d->type == SCSI_TYPE_ROM ? SCSI_ROM_MAJOR : SCSI_DISK_MAJOR,
			      index * SCSI_MINOR_STRIDE);
	d->disk.capacity=d->logical_blocks*ratio;
	d->disk.logical_block_size=d->sector_size;
	d->disk.read_only=d->type==SCSI_TYPE_ROM||d->write_protected;
	d->disk.queue=&d->queue,d->disk.ops=&scsi_disk_ops,d->disk.private=d;
	return add_disk(&d->disk);
}

int scsi_disk_remove(scsi_device*d){
	if(unlikely(!d))RET(EINVAL);
	d->online=false;
	if(d->type!=SCSI_TYPE_DISK&&d->type!=SCSI_TYPE_ROM)return 0;
	return del_disk(&d->disk);
}
