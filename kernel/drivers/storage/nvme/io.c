/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * NVMe synchronous I/O and block-device adapter.
 */

#define TAG "nvme-io"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/soc/dma.h>
#include"nvme.h"

static void nvme_copy_to_buffer(nvme_controller*c,bio*b){
	size_t offset=0;
	for(size_t i=0;i<b->vec_count;i++){
		memcpy((uint8_t*)c->data_buffer+offset,bio_vec_data(&b->vecs[i]),b->vecs[i].len);
		offset+=b->vecs[i].len;
	}
}

static void nvme_copy_from_buffer(nvme_controller*c,bio*b){
	size_t offset=0;
	for(size_t i=0;i<b->vec_count;i++){
		memcpy(bio_vec_data(&b->vecs[i]),(uint8_t*)c->data_buffer+offset,b->vecs[i].len);
		offset+=b->vecs[i].len;
	}
}

static int nvme_build_prp(nvme_queue*q,nvme_command*command,size_t length,uint64_t first){
	nvme_controller*c=q->controller;
	unsigned pages;
	if(!length)return 0;
	pages=(unsigned)(((first%NVME_PAGE_SIZE)+length+NVME_PAGE_SIZE-1U)/NVME_PAGE_SIZE);
	if(pages==1U)return 0;
	if(pages==2U){
		command->prp2=nvme_le64(first+NVME_PAGE_SIZE-(first%NVME_PAGE_SIZE));
		return 0;
	}
	if(pages>NVME_PRP_ENTRIES)return E2BIG;
	for(unsigned i=1;i<pages;i++)q->prp_list[i-1]=nvme_le64(first+(uint64_t)i*NVME_PAGE_SIZE-(first%NVME_PAGE_SIZE));
	dma_sync_single_for_device(c->dma_device,q->prp_list_dma,NVME_PAGE_SIZE,DMA_TO_DEVICE);
	command->prp2=nvme_le64(q->prp_list_dma);
	return 0;
}

static int nvme_submit_io(nvme_namespace*n,nvme_command*command,size_t length){
	nvme_controller*c=n->controller;
	nvme_queue*q=&c->io;
	nvme_completion completion={0};
	int r;
	if(length){
		command->prp1=nvme_le64(c->data_dma);
		r=nvme_build_prp(q,command,length,c->data_dma);
		if(r)return r;
		dma_sync_single_for_device(c->dma_device,c->data_dma,length,command->opcode==NVME_NVM_READ?DMA_FROM_DEVICE:DMA_TO_DEVICE);
	}
	return nvme_queue_command(q,command,&completion);
}

int nvme_io_transfer(nvme_namespace*n,bio*b){
	nvme_command command={0};
	nvme_controller*c=n?n->controller:NULL;
	uint64_t byte_offset;
	uint64_t lba;
	unsigned blocks;
	int r;
	if(unlikely(!n||!b||!c||!n->block_size))return EINVAL;
	if((r=mutex_lock_uninterruptible(&c->controller_lock))!=0)return r;
	if(unlikely(c->stopping||!c->enabled||c->failed)){
		r=ENODEV;
		goto unlock;
	}
	if(unlikely(!b->bytes||b->bytes>c->max_transfer)){
		r=E2BIG;
		goto unlock;
	}
	byte_offset=b->sector*(uint64_t)BLOCK_SECTOR_SIZE;
	if(unlikely(byte_offset%n->block_size||b->bytes%n->block_size)){
		r=EINVAL;
		goto unlock;
	}
	lba=byte_offset/n->block_size;
	blocks=(unsigned)(b->bytes/n->block_size);
	if(unlikely(!blocks||blocks>UINT16_MAX)){
		r=E2BIG;
		goto unlock;
	}
	if(b->op==BIO_WRITE)nvme_copy_to_buffer(c,b);
	command.opcode=b->op==BIO_READ?NVME_NVM_READ:NVME_NVM_WRITE;
	command.nsid=nvme_le32(n->id);
	command.rw.slba=nvme_le64(lba);
	command.rw.length=nvme_le16((uint16_t)(blocks-1U));
	r=nvme_submit_io(n,&command,b->bytes);
	if(!r&&b->op==BIO_READ){
		dma_sync_single_for_cpu(c->dma_device,c->data_dma,b->bytes,DMA_FROM_DEVICE);
		nvme_copy_from_buffer(c,b);
	}
unlock:
	mutex_unlock(&c->controller_lock);
	return r;
}

static int nvme_namespace_submit(gendisk*d,bio*b){
	nvme_namespace*n=d?d->private:NULL;
	int r=nvme_io_transfer(n,b);
	bio_endio(b,r);
	return 0;
}

int nvme_io_flush(nvme_namespace*n){
	nvme_command command={0};
	int r;
	if(unlikely(!n||!n->controller))return EINVAL;
	if((r=mutex_lock_uninterruptible(&n->controller->controller_lock))!=0)return r;
	if(unlikely(n->controller->stopping||!n->controller->enabled||
		n->controller->failed)){
		mutex_unlock(&n->controller->controller_lock);
		return ENODEV;
	}
	command.opcode=NVME_NVM_FLUSH;
	command.nsid=nvme_le32(n->id);
	r=nvme_submit_io(n,&command,0);
	mutex_unlock(&n->controller->controller_lock);
	return r;
}

static int nvme_namespace_flush(gendisk*d){
	return nvme_io_flush(d?d->private:NULL);
}

const block_device_operations nvme_block_ops={
	.submit=nvme_namespace_submit,
	.flush=nvme_namespace_flush,
};
