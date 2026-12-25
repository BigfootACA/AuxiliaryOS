/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Memory-backed block device
 *
 */

#include<kernel/storage/block.h>
#include<kernel/mm/memory.h>

typedef struct ramdisk{
	gendisk disk;
	request_queue queue;
	uint8_t*data;
	size_t bytes;
}ramdisk;

static int ramdisk_submit(gendisk*d,bio*b){
	ramdisk*rd=d?d->private:NULL;
	size_t i,off;
	uint64_t base;
	if(unlikely(!rd||!b))RET(EINVAL);
	if(unlikely(b->sector>UINT64_MAX/BLOCK_SECTOR_SIZE))RET(EOVERFLOW);
	base=b->sector*BLOCK_SECTOR_SIZE;
	if(unlikely(base>rd->bytes||b->bytes>rd->bytes-base))RET(EIO);
	off=(size_t)base;
	for(i=0;i<b->vec_count;i++){
		if(b->op==BIO_WRITE)memcpy(rd->data+off,bio_vec_data(&b->vecs[i]),b->vecs[i].len);
		else memcpy(bio_vec_data(&b->vecs[i]),rd->data+off,b->vecs[i].len);
		off+=b->vecs[i].len;
	}
	bio_endio(b,0);
	return 0;
}

static int ramdisk_flush(gendisk*d){
	(void)d;
	return 0;
}

static int ramdisk_reset(gendisk*d,bool extended_verify){
	ramdisk*rd=d?d->private:NULL;
	if(!rd||!rd->data)RET(EINVAL);
	/* RAM has no command engine or volatile device cache to reset. */
	if(extended_verify&&rd->disk.capacity!=rd->bytes/BLOCK_SECTOR_SIZE)RET(EIO);
	return 0;
}

static const block_device_operations ramdisk_ops={
	.submit=ramdisk_submit,
	.flush=ramdisk_flush,
	.reset=ramdisk_reset,
};

int ramdisk_create(const char*name,dev_t dev,size_t bytes,gendisk**out){
	ramdisk*rd;
	int r;
	if(unlikely(!name||!name[0]||bytes<BLOCK_SECTOR_SIZE||bytes%BLOCK_SECTOR_SIZE))RET(EINVAL);
	if(unlikely(!(rd=zalloc(sizeof(*rd)))))RET(ENOMEM);
	if(unlikely(!(rd->data=kvzalloc(bytes)))){
		free(rd);
		RET(ENOMEM);
	}
	rd->bytes=bytes;
	blk_queue_init(&rd->queue);
	strlcpy(rd->disk.name,name,sizeof(rd->disk.name));
	rd->disk.dev=dev;
	rd->disk.capacity=bytes/BLOCK_SECTOR_SIZE;
	rd->disk.logical_block_size=BLOCK_SECTOR_SIZE;
	rd->disk.physical_block_size=BLOCK_SECTOR_SIZE;
	rd->disk.queue=&rd->queue;
	rd->disk.ops=&ramdisk_ops;
	rd->disk.private=rd;
	if(unlikely((r=add_disk(&rd->disk))!=0)){
		kvfree(rd->data);
		free(rd);
		return r;
	}
	if(out)*out=&rd->disk;
	return 0;
}
