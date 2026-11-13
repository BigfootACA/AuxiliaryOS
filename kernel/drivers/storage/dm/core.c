/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Device mapper core: each dm-N owns a sorted table of targets and splits
 * every request at target boundaries, handing each piece to its target.
 */

#define TAG "dm"
#include<errno.h>
#include<defines.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/device-mapper.h>
#include<kernel/task/sync.h>
#include<stdio.h>
#include"dm-internal.h"

typedef struct dm_device{
	gendisk disk;
	request_queue queue;
	dm_target*targets;
	size_t count;
	bool used;
}dm_device;

static mutex dm_lock=mutex_initiator("dm");
static dm_device dm_devices[DM_DEVICES_MAX];

/* The target holding sector; the table is sorted and has no gaps. */
static dm_target*dm_find(dm_device*dm,sector_t sector){
	size_t low=0,high=dm->count;
	while(low<high){
		size_t middle=low+(high-low)/2U;
		dm_target*target=&dm->targets[middle];
		if(sector<target->start)high=middle;
		else if(sector-target->start>=target->length)low=middle+1U;
		else return target;
	}
	return NULL;
}

static int dm_flush_targets(dm_device*dm){
	int first=0;
	for(size_t index=0;index<dm->count;index++){
		dm_target*target=&dm->targets[index];
		int r=target->type->flush?target->type->flush(target):0;
		if(r&&!first)first=r;
	}
	return first;
}

static int dm_submit(gendisk*disk,bio*b){
	dm_device*dm=disk?disk->private:NULL;
	sector_t sector;
	int error=0;
	if(unlikely(!dm||!b))RET(EINVAL);
	if(b->op==BIO_FLUSH){
		bio_endio(b,dm_flush_targets(dm));
		return 0;
	}
	if(b->op==BIO_RESET){
		bio_endio(b,0);
		return 0;
	}
	if(b->op==BIO_WRITE&&disk->read_only)error=EROFS;
	sector=b->sector;
	for(size_t index=0;!error&&index<b->vec_count;index++){
		uint8_t*data=b->vecs[index].data;
		size_t left=b->vecs[index].len;
		if(left%BLOCK_SECTOR_SIZE){
			error=EINVAL;
			break;
		}
		while(left&&!error){
			dm_target*target=dm_find(dm,sector);
			sector_t inside;
			size_t chunk;
			if(!target){
				error=EIO;
				break;
			}
			inside=sector-target->start;
			chunk=dm_target_chunk_bytes(target->length-inside,left);
			if(!chunk){
				error=EIO;
				break;
			}
			error=target->type->io(target,b->op,inside,data,chunk,
				b->holder,b->raw_write_unprotected);
			data+=chunk,left-=chunk,sector+=chunk/BLOCK_SECTOR_SIZE;
		}
	}
	bio_endio(b,error);
	return 0;
}

static int dm_flush(gendisk*disk){
	dm_device*dm=disk?disk->private:NULL;
	return dm?dm_flush_targets(dm):EINVAL;
}

static int dm_reset(gendisk*disk,bool extended_verify){
	(void)extended_verify;
	return disk&&disk->private?0:EINVAL;
}

static const block_device_operations dm_ops={
	.submit=dm_submit,
	.flush=dm_flush,
	.reset=dm_reset,
};

static void dm_release_targets(dm_target*targets,size_t count){
	for(size_t index=0;index<count;index++)
		if(targets[index].type&&targets[index].type->release)
			targets[index].type->release(&targets[index]);
}

/* Contiguous from sector 0, aligned to the block size every target can serve. */
static int dm_check_table(const dm_target*targets,size_t count,bool read_only,unsigned*block,sector_t*capacity){
	sector_t next=0;
	unsigned size=BLOCK_SECTOR_SIZE;
	for(size_t index=0;index<count;index++){
		const dm_target*target=&targets[index];
		if(!target->type||!target->type->io||!target->length||target->start!=next)return EINVAL;
		if(target->length>UINT64_MAX-next)return EOVERFLOW;
		if(target->device){
			if(target->device->logical_block_size>size)size=target->device->logical_block_size;
			if(!read_only&&blk_disk_read_only(target->device))return EROFS;
		}
		next+=target->length;
	}
	for(size_t index=0;index<count;index++){
		const dm_target*target=&targets[index];
		sector_t ratio=size/BLOCK_SECTOR_SIZE;
		if(target->start%ratio||target->length%ratio||(target->device&&target->offset%ratio))return EINVAL;
	}
	*block=size,*capacity=next;
	return 0;
}

int dm_create(const char*label,const dm_target*targets,size_t count,bool read_only,gendisk**out){
	dm_device*dm=NULL;
	unsigned index,block;
	sector_t capacity;
	int r;
	if(unlikely(!targets||!count||!out))RET(EINVAL);
	if(label&&strlen(label)>=sizeof(dm->disk.part_label))RET(ENAMETOOLONG);
	if((r=dm_check_table(targets,count,read_only,&block,&capacity))!=0)return r;
	mutex_lock_uninterruptible(&dm_lock);
	for(index=0;index<DM_DEVICES_MAX&&dm_devices[index].used;index++);
	if(index==DM_DEVICES_MAX){
		mutex_unlock(&dm_lock);
		RET(ENOSPC);
	}
	dm=&dm_devices[index];
	memset(dm,0,sizeof(*dm));
	if(!(dm->targets=malloc(count*sizeof(*targets)))){
		mutex_unlock(&dm_lock);
		RET(ENOMEM);
	}
	memcpy(dm->targets,targets,count*sizeof(*targets));
	dm->count=count;
	blk_queue_init(&dm->queue);
	(void)snprintf(dm->disk.name,sizeof(dm->disk.name),"dm-%u",index);
	if(label)strlcpy(dm->disk.part_label,label,sizeof(dm->disk.part_label));
	dm->disk.dev=makedev(DM_MAJOR,index);
	dm->disk.capacity=capacity;
	dm->disk.logical_block_size=block;
	dm->disk.physical_block_size=block;
	dm->disk.read_only=read_only;
	/* As Linux dm, a mapped device is not scanned for a partition table. */
	dm->disk.no_partition_scan=true;
	dm->disk.queue=&dm->queue;
	dm->disk.ops=&dm_ops;
	dm->disk.private=dm;
	dm->used=true;
	if((r=add_disk(&dm->disk))!=0){
		free(dm->targets);
		memset(dm,0,sizeof(*dm));
		mutex_unlock(&dm_lock);
		return r;
	}
	*out=&dm->disk;
	mutex_unlock(&dm_lock);
	return 0;
}

int dm_remove(gendisk*disk){
	dm_device*dm=disk?disk->private:NULL;
	int r;
	if(unlikely(!dm||dm<dm_devices||dm>=dm_devices+DM_DEVICES_MAX||&dm->disk!=disk))RET(EINVAL);
	mutex_lock_uninterruptible(&dm_lock);
	if(!dm->used){
		mutex_unlock(&dm_lock);
		RET(EINVAL);
	}
	if((r=del_disk(disk))!=0){
		mutex_unlock(&dm_lock);
		return r;
	}
	dm_release_targets(dm->targets,dm->count);
	free(dm->targets);
	memset(dm,0,sizeof(*dm));
	mutex_unlock(&dm_lock);
	return 0;
}
