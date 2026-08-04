/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * VirtIO block device
 */

#define TAG "virtio-blk"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/block.h>
#include<kernel/dma.h>
#include<kernel/sync.h>
#include<kernel/task.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/virtio.h>
#include<platform.h>

#define VIRTIO_ID_BLOCK 2
#define VIRTIO_BLK_F_SIZE_MAX 1
#define VIRTIO_BLK_F_SEG_MAX 2
#define VIRTIO_BLK_F_RO 5
#define VIRTIO_BLK_F_BLK_SIZE 6
#define VIRTIO_BLK_F_FLUSH 9
#define VIRTIO_BLK_T_IN 0
#define VIRTIO_BLK_T_OUT 1
#define VIRTIO_BLK_T_FLUSH 4
#define VIRTIO_BLK_S_OK 0
#define VIRTIO_BLK_S_IOERR 1
#define VIRTIO_BLK_S_UNSUPP 2
#define VIRTIO_BLK_BOUNCE_SIZE (128U*1024U)
#define VIRTIO_BLK_MAJOR 254

#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
#define vblk_le32(v) __builtin_bswap32((uint32_t)(v))
#define vblk_le64(v) __builtin_bswap64((uint64_t)(v))
#else
#define vblk_le32(v) ((uint32_t)(v))
#define vblk_le64(v) ((uint64_t)(v))
#endif

typedef struct virtio_blk_req{
	uint32_t type;
	uint32_t reserved;
	uint64_t sector;
}cdecl_attr_packed virtio_blk_req;

typedef struct virtio_blk{
	virtio_device*vdev;
	virtio_queue*vq;
	request_queue queue;
	gendisk disk;
	completion complete;
	virtio_blk_req*request;
	dma_addr_t request_dma;
	uint8_t*status;
	dma_addr_t status_dma;
	uint8_t*bounce;
	dma_addr_t bounce_dma;
	size_t bounce_size;
	bio*pending;
}virtio_blk;

static int vblk_status(uint8_t status){
	switch(status){
		case VIRTIO_BLK_S_OK:return 0;
		case VIRTIO_BLK_S_UNSUPP:return ENOTSUP;
		default:return EIO;
	}
}

static void vblk_copy_to_bounce(virtio_blk*blk,bio*b){
	size_t i,off=0;
	for(i=0;i<b->vec_count;i++){
		memcpy(blk->bounce+off,b->vecs[i].data,b->vecs[i].len);
		off+=b->vecs[i].len;
	}
}

static void vblk_copy_from_bounce(virtio_blk*blk,bio*b){
	size_t i,off=0;
	for(i=0;i<b->vec_count;i++){
		memcpy(b->vecs[i].data,blk->bounce+off,b->vecs[i].len);
		off+=b->vecs[i].len;
	}
}

static int vblk_submit_req(virtio_blk*blk,bio*b,uint32_t type){
	virtio_sg sg[3];
	void*cookie;
	uint32_t used;
	int r;
	if(unlikely(blk->pending))RET(EBUSY);
	if(unlikely(b->bytes>blk->bounce_size))RET(E2BIG);
	if(type==VIRTIO_BLK_T_OUT)vblk_copy_to_bounce(blk,b);
	blk->request->type=vblk_le32(type);
	blk->request->reserved=0;
	blk->request->sector=vblk_le64(b->sector);
	*blk->status=0xff;
	dma_sync_single_for_device(blk->vdev->dev,blk->request_dma,sizeof(*blk->request),DMA_TO_DEVICE);
	if(b->bytes)dma_sync_single_for_device(blk->vdev->dev,blk->bounce_dma,b->bytes,
		type==VIRTIO_BLK_T_IN?DMA_FROM_DEVICE:DMA_TO_DEVICE);
	dma_sync_single_for_device(blk->vdev->dev,blk->status_dma,sizeof(*blk->status),DMA_FROM_DEVICE);
	sg[0]=(virtio_sg){.addr=blk->request,.length=sizeof(*blk->request)};
	if(type==VIRTIO_BLK_T_FLUSH){
		sg[1]=(virtio_sg){.addr=blk->status,.length=1,.device_writes=true};
		r=virtio_queue_add(blk->vq,sg,2,b);
	}else{
		sg[1]=(virtio_sg){.addr=blk->bounce,.length=b->bytes,.device_writes=type==VIRTIO_BLK_T_IN};
		sg[2]=(virtio_sg){.addr=blk->status,.length=1,.device_writes=true};
		r=virtio_queue_add(blk->vq,sg,3,b);
	}
	if(unlikely(r!=0))return r;
	blk->pending=b;
	completion_reinit(&blk->complete);
	virtio_queue_kick(blk->vq);
	/*
	 * The block driver's probe registers the disk before its transport probe
	 * has unmasked the shared IRQ. Partition discovery can therefore submit
	 * the first request before either interrupts or the scheduler can wake a
	 * completion. Poll the used ring for this boot-time request; ordinary I/O
	 * continues to sleep on the interrupt-driven completion below.
	 */
	if(unlikely(!sched_is_enabled())){
		while(!(cookie=virtio_queue_get_buf(blk->vq,&used)))cpu_relax();
	}else{
		r=wait_for_completion(&blk->complete);
		if(unlikely(r!=0)){
			log_debug("request completion failed: %s",strerror(r));
			goto out;
		}
		cookie=virtio_queue_get_buf(blk->vq,&used);
	}
	if(unlikely(cookie!=b)){
		log_debug("request completed with an invalid virtqueue cookie");
		r=EIO;
		goto out;
	}
	dma_sync_single_for_cpu(blk->vdev->dev,blk->status_dma,sizeof(*blk->status),DMA_FROM_DEVICE);
	r=vblk_status(*blk->status);
	if(unlikely(r!=0))log_debug(
		"request type %u sector %"FMT_U64" failed with device status %u (used %u)",
		type,b->sector,(unsigned)*blk->status,used
	);
	if(!r&&type==VIRTIO_BLK_T_IN){
		dma_sync_single_for_cpu(blk->vdev->dev,blk->bounce_dma,b->bytes,DMA_FROM_DEVICE);
		vblk_copy_from_bounce(blk,b);
	}
out:
	blk->pending=NULL;
	return r;
}

static int vblk_submit(gendisk*d,bio*b){
	virtio_blk*blk=d?d->private:NULL;
	int r;
	if(unlikely(!blk||!b))RET(EINVAL);
	r=vblk_submit_req(blk,b,b->op==BIO_READ?VIRTIO_BLK_T_IN:VIRTIO_BLK_T_OUT);
	bio_endio(b,r);
	return 0;
}

static int vblk_flush(gendisk*d){
	virtio_blk*blk=d?d->private:NULL;
	bio b={.disk=d,.op=BIO_FLUSH};
	if(unlikely(!blk))RET(EINVAL);
	if(!(blk->vdev->features&BIT(VIRTIO_BLK_F_FLUSH)))return 0;
	return vblk_submit_req(blk,&b,VIRTIO_BLK_T_FLUSH);
}

static const block_device_operations vblk_ops={
	.submit=vblk_submit,
	.flush=vblk_flush,
};

static bool vblk_irq(virtio_queue*vq){
	virtio_blk*blk=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	if(unlikely(!blk||!blk->pending))return false;
	complete(&blk->complete);
	return true;
}

static int vblk_read_config(virtio_device*vdev,size_t off,void*buf,size_t len){
	if(unlikely(!vdev->ops->read_config))RET(ENOTSUP);
	return vdev->ops->read_config(vdev,off,buf,len);
}

static int vblk_probe(virtio_device*vdev){
	virtio_blk*blk;
	uint64_t capacity;
	uint32_t block_size=BLOCK_SECTOR_SIZE;
	uint16_t qsize;
	int r;
	uint64_t wanted=BIT(VIRTIO_BLK_F_RO)|BIT(VIRTIO_BLK_F_BLK_SIZE)|BIT(VIRTIO_BLK_F_FLUSH);
	if(unlikely(!vdev||vdev->device_id!=VIRTIO_ID_BLOCK))RET(EINVAL);
	if(unlikely(!(blk=zalloc(sizeof(*blk)))))RET(ENOMEM);
	blk->vdev=vdev;
	vdev->driver_data=blk;
	dev_debug(vdev->dev,"virtio-blk: negotiating features");
	if(unlikely((r=virtio_negotiate_features(vdev,wanted))!=0)){
		log_warn("virtio-blk: feature negotiation failed: %s",strerror(r));
		goto fail;
	}
	dev_debug(vdev->dev,"virtio-blk: negotiated 0x%"FMT_H64,vdev->features);
	if(unlikely((r=vblk_read_config(vdev,0,&capacity,sizeof(capacity)))!=0)){
		log_warn("virtio-blk: read capacity config failed: %s",strerror(r));
		goto fail;
	}
	capacity=vblk_le64(capacity);
	if(vdev->features&BIT(VIRTIO_BLK_F_BLK_SIZE)){
		if(unlikely((r=vblk_read_config(vdev,20,&block_size,sizeof(block_size)))!=0))goto fail;
		block_size=vblk_le32(block_size);
	}
	if(unlikely(!capacity||block_size<BLOCK_SECTOR_SIZE||block_size%BLOCK_SECTOR_SIZE)){r=EINVAL;goto fail;}
	qsize=vdev->ops->get_queue_size(vdev,0);
	if(unlikely(qsize<3)){r=ENOSPC;goto fail;}
	if(unlikely(!(blk->vq=virtio_queue_create(vdev,0,qsize)))){r=ENOMEM;goto fail;}
	blk->request=dma_alloc_coherent(vdev->dev,sizeof(*blk->request),&blk->request_dma);
	blk->status=dma_alloc_coherent(vdev->dev,sizeof(*blk->status),&blk->status_dma);
	blk->bounce_size=VIRTIO_BLK_BOUNCE_SIZE;
	blk->bounce=dma_alloc_coherent(vdev->dev,blk->bounce_size,&blk->bounce_dma);
	if(unlikely(!blk->request||!blk->status||!blk->bounce)){r=ENOMEM;goto fail_dma;}
	completion_init(&blk->complete,"virtio-blk");
	blk_queue_init(&blk->queue);
	strlcpy(blk->disk.name,"vda",sizeof(blk->disk.name));
	blk->disk.dev=makedev(VIRTIO_BLK_MAJOR,0);
	blk->disk.capacity=capacity;
	blk->disk.logical_block_size=block_size;
	blk->disk.read_only=!!(vdev->features&BIT(VIRTIO_BLK_F_RO));
	blk->disk.queue=&blk->queue;
	blk->disk.ops=&vblk_ops;
	blk->disk.private=blk;
	/* The transport calls this through virtio_queue_interrupt(). */
	virtio_queue_set_callback(blk->vq,vblk_irq);
	if(unlikely((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0))goto fail_dma;
	if(unlikely((r=add_disk(&blk->disk))!=0))goto fail_dma;
	log_info("vda: %"FMT_U64" sectors, logical block %u%s",
		capacity,block_size,blk->disk.read_only?", read-only":"");
	return 0;
fail_dma:
	virtio_reset_device(vdev);
	if(blk->bounce)dma_free_coherent(vdev->dev,blk->bounce_size,blk->bounce,blk->bounce_dma);
	if(blk->status)dma_free_coherent(vdev->dev,1,blk->status,blk->status_dma);
	if(blk->request)dma_free_coherent(vdev->dev,sizeof(*blk->request),blk->request,blk->request_dma);
fail_queue:
	if(blk->vq)virtio_queue_delete(blk->vq);
fail:
	vdev->driver_data=NULL;
	free(blk);
	return r;
}

static const virtio_device_id vblk_ids[]={
	{VIRTIO_ID_BLOCK,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver vblk_driver={
	.name="virtio-blk",
	.ids=vblk_ids,
	.features=BIT(VIRTIO_BLK_F_RO)|BIT(VIRTIO_BLK_F_BLK_SIZE)|BIT(VIRTIO_BLK_F_FLUSH),
	.probe=vblk_probe,
};

static void vblk_register(void){
	int r=virtio_register_driver(&vblk_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-blk: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(vblk_register);
