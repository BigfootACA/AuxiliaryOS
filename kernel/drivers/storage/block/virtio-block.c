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
#include<stdio.h>
#include<limits.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/storage/block.h>
#include<kernel/soc/dma.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/virtio/virtio.h>
#include<platform.h>

#include<kernel/storage/virtio-block-test.h>
#include"virtio-block-private.h"

#define VIRTIO_ID_BLOCK 2
#define VIRTIO_BLK_F_SIZE_MAX 1
#define VIRTIO_BLK_F_SEG_MAX 2
#define VIRTIO_BLK_F_RO 5
#define VIRTIO_BLK_F_BLK_SIZE 6
#define VIRTIO_BLK_F_FLUSH 9
#define VIRTIO_BLK_F_TOPOLOGY 10
#define VIRTIO_BLK_F_DISCARD 13
#define VIRTIO_BLK_F_SECURE_ERASE 16
#define VIRTIO_BLK_T_IN 0
#define VIRTIO_BLK_T_OUT 1
#define VIRTIO_BLK_T_FLUSH 4
#define VIRTIO_BLK_T_GET_ID 8
#define VIRTIO_BLK_S_OK 0
#define VIRTIO_BLK_S_IOERR 1
#define VIRTIO_BLK_S_UNSUPP 2
#define VIRTIO_BLK_T_DISCARD 11
#define VIRTIO_BLK_T_SECURE_ERASE 14
#define VIRTIO_BLK_MAJOR 254
#define VIRTIO_BLK_MINOR_STRIDE 16U
#define VIRTIO_BLK_RAW_IO_SIZE (128U*1024U)
#define VIRTIO_BLK_CFG_DISCARD_SECTORS 36U
#define VIRTIO_BLK_CFG_DISCARD_SEGMENTS 40U
#define VIRTIO_BLK_CFG_DISCARD_ALIGNMENT 44U
#define VIRTIO_BLK_CFG_TOPOLOGY 24U
#define VIRTIO_BLK_CFG_SECURE_SECTORS 60U
#define VIRTIO_BLK_CFG_SECURE_SEGMENTS 64U
#define VIRTIO_BLK_CFG_SECURE_ALIGNMENT 68U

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

typedef struct virtio_blk_range{
	uint64_t sector;
	uint32_t num_sectors;
	uint32_t flags;
}cdecl_attr_packed virtio_blk_range;

typedef struct vblk_request{
	struct vblk_request*next,*completed_next;
	bio*bio;
	virtio_blk_req*header;
	dma_addr_t header_dma;
	uint8_t*status;
	dma_addr_t status_dma;
	virtio_blk_range*range;
	dma_addr_t range_dma;
	uint8_t*bounce;
	dma_addr_t bounce_dma;
	size_t bounce_size;
	virtio_sg*sg;
	size_t nsg;
	uint32_t type,used;
	bool completed;
}vblk_request;

typedef struct virtio_blk{
	virtio_device*vdev;
	virtio_queue*vq;
	unsigned index;
	request_queue queue;
	gendisk disk;
	mutex submit_lock;
	spinlock completion_lock;
	work_struct completion_work;
	vblk_request*requests;
	vblk_request*completed_head,*completed_tail;
	unsigned pending_count;
	bool aborted;
	bool removed;
}virtio_blk;

static spinlock vblk_disk_lock=spinlock_initiator;
static unsigned vblk_next_index;

static int vblk_alloc_index(unsigned*index){
	if(unlikely(!index))RET(EINVAL);
	spinlock_lock(&vblk_disk_lock);
	if(unlikely(vblk_next_index>(UINT_MAX-VIRTIO_BLK_MINOR_STRIDE+1U)/
		VIRTIO_BLK_MINOR_STRIDE)){
		spinlock_unlock(&vblk_disk_lock);
		RET(ENOSPC);
	}
	*index=vblk_next_index++;
	spinlock_unlock(&vblk_disk_lock);
	return 0;
}

static void vblk_disk_name(char*name,size_t size,unsigned index){
	char suffix[sizeof(unsigned)*3U+1U];
	size_t pos=sizeof(suffix)-1U;
	if(unlikely(!name||!size))return;
	suffix[pos]=0;
	do{
		suffix[--pos]=(char)('a'+index%26U);
		if(index<26U)break;
		index=index/26U-1U;
	}while(pos);
	strlcpy(name,"vd",size);
	strlcat(name,suffix+pos,size);
}

static int vblk_status(uint8_t status){
	switch(status){
		case VIRTIO_BLK_S_OK:return 0;
		case VIRTIO_BLK_S_UNSUPP:return ENOTSUP;
		default:return EIO;
	}
}

static void vblk_request_free(virtio_blk*blk,vblk_request*request){
	if(!blk||!request)return;
	free(request->sg);
	if(request->bounce)dma_free_coherent(
		blk->vdev->dev,request->bounce_size,request->bounce,request->bounce_dma
	);
	if(request->range)dma_free_coherent(
		blk->vdev->dev,sizeof(*request->range),request->range,request->range_dma
	);
	if(request->status)dma_free_coherent(
		blk->vdev->dev,sizeof(*request->status),request->status,request->status_dma
	);
	if(request->header)dma_free_coherent(
		blk->vdev->dev,sizeof(*request->header),request->header,request->header_dma
	);
	free(request);
}

static void vblk_copy_to_buffer(const bio*b,uint8_t*buffer){
	size_t off=0;
	for(size_t i=0;i<b->vec_count;i++){
		memcpy(buffer+off,bio_vec_data(&b->vecs[i]),b->vecs[i].len);
		off+=b->vecs[i].len;
	}
}

static void vblk_copy_from_buffer(bio*b,const uint8_t*buffer){
	size_t off=0;
	for(size_t i=0;i<b->vec_count;i++){
		memcpy(bio_vec_data(&b->vecs[i]),buffer+off,b->vecs[i].len);
		off+=b->vecs[i].len;
	}
}

static void vblk_request_unlink_locked(virtio_blk*blk,vblk_request*request){
	vblk_request**at;
	for(at=&blk->requests;*at&&*at!=request;at=&(*at)->next);
	if(*at)*at=request->next;
	request->next=NULL;
}

static bool vblk_queue_completed_locked(virtio_blk*blk,vblk_request*request){
	if(request->completed)return false;
	request->completed=true;
	request->completed_next=NULL;
	if(blk->completed_tail)blk->completed_tail->completed_next=request;
	else blk->completed_head=request;
	blk->completed_tail=request;
	return true;
}
static int vblk_request_status(virtio_blk*blk,vblk_request*request){
	bio*b=request?request->bio:NULL;
	uint32_t max_used;
	int r;
	if(unlikely(!b))return EINVAL;
	if(unlikely(__atomic_load_n(&blk->removed,__ATOMIC_ACQUIRE)))return ENODEV;
	max_used=(request->type==VIRTIO_BLK_T_IN||request->type==VIRTIO_BLK_T_GET_ID)?
		(uint32_t)b->bytes+1U:1U;
	if(unlikely(request->used<1U||request->used>max_used||
		(request->type!=VIRTIO_BLK_T_IN&&request->type!=VIRTIO_BLK_T_GET_ID&&
		request->used!=1U))){
		log_debug("request type %u returned invalid used length %u (maximum %u)",
			request->type,request->used,max_used);
		return EPROTO;
	}
	r=vblk_status(*request->status);
	if(unlikely(r!=0))log_debug(
		"request type %u sector %"FMT_U64" failed with device status %u (used %u)",
		request->type,b->sector,(unsigned)*request->status,request->used
	);
	return r;
}

static int vblk_complete_request(virtio_blk*blk,vblk_request*request){
	int status=__atomic_load_n(&blk->aborted,__ATOMIC_ACQUIRE)?
		EIO:vblk_request_status(blk,request);
	bio*b=request->bio;
	if(!status&&request->bounce&&request->type==VIRTIO_BLK_T_IN&&b->crypt_ctx){
#ifdef CONFIG_FULL_SELFTEST
		status=virtio_blk_hwkm_transform(
			&blk->queue,b,request->bounce,request->bounce_size,false
		);
#else
		status=ENOTSUP;
#endif
	}
	if(!status&&request->bounce&&request->type==VIRTIO_BLK_T_IN)
		vblk_copy_from_buffer(b,request->bounce);
	uintn_t flags=spinlock_lock_irqsave(&blk->completion_lock);
	vblk_request_unlink_locked(blk,request);
	spinlock_unlock_irqrestore(&blk->completion_lock,flags);
	bio_endio(b,status);
	vblk_request_free(blk,request);
	flags=spinlock_lock_irqsave(&blk->completion_lock);
	if(blk->pending_count)blk->pending_count--;
	spinlock_unlock_irqrestore(&blk->completion_lock,flags);
	return status;
}

static vblk_request*vblk_take_completed(virtio_blk*blk,vblk_request*expected){
	vblk_request**at,*previous=NULL,*request=NULL;
	uintn_t flags=spinlock_lock_irqsave(&blk->completion_lock);
	for(at=&blk->completed_head;*at;at=&(*at)->completed_next){
		if(!expected||*at==expected){
			request=*at;
			*at=request->completed_next;
			if(blk->completed_tail==request)blk->completed_tail=previous;
			request->completed_next=NULL;
			break;
		}
		previous=*at;
	}
	spinlock_unlock_irqrestore(&blk->completion_lock,flags);
	return request;
}

static void vblk_completion_work(work_struct*work){
	virtio_blk*blk=container_of_work(work,virtio_blk,completion_work);
	vblk_request*request;
	while((request=vblk_take_completed(blk,NULL))!=NULL)
		(void)vblk_complete_request(blk,request);
}

static vblk_request*vblk_submit_req(virtio_blk*blk,bio*b,uint32_t type,int*error){
	vblk_request*request;
	size_t nsg;
	bool range=type==VIRTIO_BLK_T_DISCARD||type==VIRTIO_BLK_T_SECURE_ERASE;
	int r;
	if(error)*error=0;
	if(unlikely(!blk||!b||!error))return NULL;
	if(unlikely((r=mutex_lock_uninterruptible(&blk->submit_lock))!=0))goto fail;
	if(unlikely(__atomic_load_n(&blk->removed,__ATOMIC_ACQUIRE))){
		r=ENODEV;
		goto unlock_fail;
	}
	if(unlikely(__atomic_load_n(&blk->aborted,__ATOMIC_ACQUIRE))){
		r=EIO;
		goto unlock_fail;
	}
	if(unlikely((!range&&!b->vec_count&&type!=VIRTIO_BLK_T_FLUSH)||
		b->vec_count>SIZE_MAX-2U||b->vec_count+2U>UINT16_MAX||
		(!range&&b->bytes>UINT32_MAX-1U))){
		r=E2BIG;
		goto unlock_fail;
	}
	if(unlikely(!(request=zalloc(sizeof(*request))))){
		r=ENOMEM;
		goto unlock_fail;
	}
	request->bio=b,request->type=type;
	request->header=dma_alloc_coherent(
		blk->vdev->dev,sizeof(*request->header),&request->header_dma
	);
	request->status=dma_alloc_coherent(
		blk->vdev->dev,sizeof(*request->status),&request->status_dma
	);
	if(range)request->range=dma_alloc_coherent(
		blk->vdev->dev,sizeof(*request->range),&request->range_dma
	);
	if(b->crypt_ctx&&type!=VIRTIO_BLK_T_FLUSH&&!range){
		request->bounce_size=b->bytes;
		request->bounce=dma_alloc_coherent(
			blk->vdev->dev,request->bounce_size,&request->bounce_dma
		);
	}
	nsg=type==VIRTIO_BLK_T_FLUSH?2U:
		range||request->bounce?3U:b->vec_count+2U;
	request->sg=zalloc(nsg*sizeof(*request->sg));
	if(unlikely(!request->header||!request->status||!request->sg||
		(range&&!request->range)||(b->crypt_ctx&&type!=VIRTIO_BLK_T_FLUSH&&
		!range&&!request->bounce))){
		r=ENOMEM;
		vblk_request_free(blk,request);
		goto unlock_fail;
	}
	request->nsg=nsg;
	request->header->type=vblk_le32(type);
	request->header->reserved=0;
	request->header->sector=vblk_le64(range?0:b->sector);
	*request->status=0xff;
	request->sg[0]=(virtio_sg){
		.addr=request->header,.length=sizeof(*request->header),
		.dma=request->header_dma,.dma_mapped=true,
	};
	if(range){
		if(!b->bytes||b->bytes%BLOCK_SECTOR_SIZE||
			b->bytes/BLOCK_SECTOR_SIZE>UINT32_MAX){
			r=EINVAL;
			vblk_request_free(blk,request);
			goto unlock_fail;
		}
		request->range->sector=vblk_le64(b->sector);
		request->range->num_sectors=vblk_le32((uint32_t)(
			b->bytes/BLOCK_SECTOR_SIZE));
		request->range->flags=0;
		request->sg[1]=(virtio_sg){
			.addr=request->range,.length=sizeof(*request->range),
			.dma=request->range_dma,.dma_mapped=true,
		};
	}else if(type!=VIRTIO_BLK_T_FLUSH&&request->bounce){
		if(type==VIRTIO_BLK_T_OUT)vblk_copy_to_buffer(b,request->bounce);
#ifdef CONFIG_FULL_SELFTEST
		if(type==VIRTIO_BLK_T_OUT&&b->crypt_ctx&&
			(r=virtio_blk_hwkm_transform(&blk->queue,b,request->bounce,
				request->bounce_size,true))!=0){
			vblk_request_free(blk,request);
			goto unlock_fail;
		}
#else
		if(type==VIRTIO_BLK_T_OUT&&b->crypt_ctx){
			r=ENOTSUP;
			vblk_request_free(blk,request);
			goto unlock_fail;
		}
#endif
		request->sg[1]=(virtio_sg){
			.addr=request->bounce,.length=b->bytes,
			.device_writes=type==VIRTIO_BLK_T_IN,
			.dma=request->bounce_dma,.dma_mapped=true,
		};
	}else if(type!=VIRTIO_BLK_T_FLUSH)for(size_t i=0;i<b->vec_count;i++)
		request->sg[i+1U]=(virtio_sg){
			.addr=bio_vec_data(&b->vecs[i]),.length=b->vecs[i].len,
			.device_writes=type==VIRTIO_BLK_T_IN||type==VIRTIO_BLK_T_GET_ID,
		};
	request->sg[nsg-1U]=(virtio_sg){
		.addr=request->status,.length=1,.device_writes=true,
		.dma=request->status_dma,.dma_mapped=true,
	};
	uintn_t flags=spinlock_lock_irqsave(&blk->completion_lock);
	request->next=blk->requests;
	blk->requests=request;
	blk->pending_count++;
	spinlock_unlock_irqrestore(&blk->completion_lock,flags);
	if(unlikely((r=virtio_queue_add(blk->vq,request->sg,nsg,request))!=0)){
		flags=spinlock_lock_irqsave(&blk->completion_lock);
		vblk_request_unlink_locked(blk,request);
		if(blk->pending_count)blk->pending_count--;
		spinlock_unlock_irqrestore(&blk->completion_lock,flags);
		vblk_request_free(blk,request);
		goto unlock_fail;
	}
	virtio_queue_kick(blk->vq);
	mutex_unlock(&blk->submit_lock);
	return request;
unlock_fail:
	mutex_unlock(&blk->submit_lock);
fail:
	*error=r;
	return NULL;
}

static int vblk_poll_request(virtio_blk*blk,vblk_request*expected){
	for(;;){
		vblk_request*request=vblk_take_completed(blk,expected);
		uint32_t used=0;
		void*cookie;
		if(request)return vblk_complete_request(blk,request);
		cookie=virtio_queue_get_buf(blk->vq,&used);
		if(cookie){
			request=cookie;
			request->used=used;
			if(request==expected)return vblk_complete_request(blk,request);
			uintn_t flags=spinlock_lock_irqsave(&blk->completion_lock);
			(void)vblk_queue_completed_locked(blk,request);
			spinlock_unlock_irqrestore(&blk->completion_lock,flags);
			continue;
		}
		if(__atomic_load_n(&blk->removed,__ATOMIC_ACQUIRE))return ENODEV;
		if(virtio_queue_is_broken(blk->vq)){
			__atomic_store_n(&blk->aborted,true,__ATOMIC_RELEASE);
			if(expected)return vblk_complete_request(blk,expected);
			return EIO;
		}
		cpu_relax();
	}
}

static void vblk_sync_end_io(bio*b){
	completion*done=b?b->private:NULL;
	if(done)complete(done);
}

int virtio_blk_sync_wait(bio*b,completion*driver_done){
	if(!b||!driver_done)RET(EINVAL);
	while(wait_for_completion(driver_done)!=0)task_yield();
	while(wait_for_completion(&b->done)!=0)task_yield();
	return b->status;
}

static int vblk_submit_sync(virtio_blk*blk,bio*b,uint32_t type){
	completion done;
	vblk_request*request;
	int r;
	completion_init(&done,"virtio-blk-sync");
	completion_init(&b->done,"virtio-blk-bio");
	b->private=&done,b->end_io=vblk_sync_end_io;
	if(!(request=vblk_submit_req(blk,b,type,&r)))return r;
	if(!sched_is_enabled())(void)vblk_poll_request(blk,request);
	return virtio_blk_sync_wait(b,&done);
}

static int vblk_discard(virtio_blk*blk,bio*b,bool secure);

static int vblk_submit(gendisk*d,bio*b){
	virtio_blk*blk=d?d->private:NULL;
	int r;
	if(unlikely(!blk||!b))RET(EINVAL);
	switch(b->op){
		case BIO_READ:
		case BIO_WRITE:{
			vblk_request*request=vblk_submit_req(
				blk,b,b->op==BIO_READ?VIRTIO_BLK_T_IN:VIRTIO_BLK_T_OUT,&r
			);
			if(!request)return r;
			if(!sched_is_enabled())(void)vblk_poll_request(blk,request);
			return 0;
		}
		case BIO_DISCARD:
		case BIO_SECURE_ERASE:
			r=vblk_discard(blk,b,b->op==BIO_SECURE_ERASE);
			bio_endio(b,r);
			return 0;
		default:return ENOTSUP;
	}
}

static void vblk_free(virtio_blk*blk);

static void vblk_release(gendisk*d){
	virtio_blk*blk=d?d->private:NULL;
	int r;
	if(!blk||d->parent||!__atomic_load_n(&blk->removed,__ATOMIC_ACQUIRE))return;
	r=del_disk(d);
	if(r){
		uintn_t flags=spinlock_lock_irqsave(&d->lifetime_lock);
		d->retry_active=false;
		spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
		log_warn("virtio-blk: deferred disk removal still busy: %s",
			strerror(r));
		return;
	}
	if(blk->vdev&&blk->vdev->driver_data==blk)
		blk->vdev->driver_data=NULL;
	d->private=NULL;
	uintn_t flags=spinlock_lock_irqsave(&d->lifetime_lock);
	d->retry_active=false;
	spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
	vblk_free(blk);
}

static int vblk_flush(gendisk*d){
	virtio_blk*blk=d?d->private:NULL;
	bio b={.disk=d,.op=BIO_FLUSH};
	if(unlikely(!blk))RET(EINVAL);
	if(unlikely(__atomic_load_n(&blk->removed,__ATOMIC_ACQUIRE)))RET(ENODEV);
	if(!(blk->vdev->features&BIT(VIRTIO_BLK_F_FLUSH)))return 0;
	return vblk_submit_sync(blk,&b,VIRTIO_BLK_T_FLUSH);
}

static const block_device_operations vblk_ops={
	.submit=vblk_submit,
	.flush=vblk_flush,
	.release=vblk_release,
};

void vblk_normalize_discard(uint64_t capacity,uint32_t sectors,
	uint32_t segments,uint32_t alignment,unsigned block_size,
	sector_t*maximum,unsigned*granularity
){
	(void)segments;
	if(!maximum||!granularity||!block_size)return;
	*maximum=MIN(sectors&&sectors<capacity?sectors:capacity,
		(sector_t)UINT32_MAX);
	*granularity=alignment&&alignment<=UINT_MAX/BLOCK_SECTOR_SIZE?
		alignment*BLOCK_SECTOR_SIZE:block_size;
}

static sector_t vblk_discard_segment_limit(sector_t maximum){
	return MIN(maximum,(sector_t)((UINT32_MAX-1U)/BLOCK_SECTOR_SIZE));
}

typedef int(*vblk_discard_submit_fn)(void*context,sector_t sector,size_t bytes);

static int vblk_discard_segments(
	sector_t start,size_t bytes,sector_t maximum,unsigned granularity,
	vblk_discard_submit_fn submit,void*context
){
	sector_t total,done=0;
	if(!submit||!maximum||!granularity||!bytes||bytes%BLOCK_SECTOR_SIZE)
		RET(EINVAL);
	total=bytes/BLOCK_SECTOR_SIZE;
	maximum=vblk_discard_segment_limit(maximum);
	if(!maximum)RET(EINVAL);
	while(done<total){
		sector_t sectors=MIN(total-done,maximum),granularity_sectors;
		int r;
		if(sectors<total-done){
			granularity_sectors=granularity/BLOCK_SECTOR_SIZE;
			if(!granularity_sectors)RET(EINVAL);
			sectors-=sectors%granularity_sectors;
			if(!sectors)RET(EINVAL);
		}
		if(sectors>SIZE_MAX/BLOCK_SECTOR_SIZE)RET(EOVERFLOW);
		if((r=submit(context,start+done,(size_t)sectors*BLOCK_SECTOR_SIZE))!=0)
			return r;
		done+=sectors;
	}
	return 0;
}

#ifdef CONFIG_FULL_SELFTEST
sector_t virtio_blk_test_discard_segment_limit(sector_t maximum){
	return vblk_discard_segment_limit(maximum);
}

int virtio_blk_test_discard_segments(
	sector_t start,size_t bytes,sector_t maximum,unsigned granularity,
	virtio_blk_test_discard_submit_fn submit,void*context
){
	return vblk_discard_segments(start,bytes,maximum,granularity,submit,context);
}
#endif

typedef struct vblk_discard_call{
	virtio_blk*blk;
	bio*b;
	uint32_t type;
}vblk_discard_call;

static int vblk_submit_discard_part(void*context,sector_t sector,size_t bytes){
	vblk_discard_call*call=context;
	bio part=*call->b;
	part.request=NULL;
	part.waiter=NULL,part.wait_status=NULL,part.bi_next=NULL;
	part.stat_active=false;
	part.sector=sector;
	part.bytes=bytes;
	return vblk_submit_sync(call->blk,&part,call->type);
}

static int vblk_discard(virtio_blk*blk,bio*b,bool secure){
	sector_t maximum=secure?b->disk->max_secure_erase_sectors:
		b->disk->max_discard_sectors;
	unsigned granularity=secure?b->disk->secure_erase_granularity:
		b->disk->discard_granularity;
	vblk_discard_call call={
		.blk=blk,.b=b,
		.type=secure?VIRTIO_BLK_T_SECURE_ERASE:VIRTIO_BLK_T_DISCARD,
	};
	if(!maximum||!granularity||!b->bytes)RET(ENOTSUP);
	return vblk_discard_segments(
		b->sector,b->bytes,maximum,granularity,
		vblk_submit_discard_part,&call
	);
}

static bool vblk_irq(virtio_queue*vq){
	virtio_blk*blk=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	bool request_done=false,broken=false;
	uintn_t flags;
	uint32_t used;
	void*cookie;
	if(unlikely(!blk))return false;
	flags=spinlock_lock_irqsave(&blk->completion_lock);
	/* Disable under the completion lock so the drain window is atomic. */
	virtio_queue_disable_cb(vq);
	do{
		while((cookie=virtio_queue_get_buf(vq,&used))!=NULL){
			vblk_request*request=cookie;
			request->used=used;
			if(request->completed)continue;
			request->completed=true;
			request->completed_next=NULL;
			if(blk->completed_tail)blk->completed_tail->completed_next=request;
			else blk->completed_head=request;
			blk->completed_tail=request;
			request_done=true;
		}
		broken=virtio_queue_is_broken(vq);
		if(broken)break;
	}while(!virtio_queue_enable_cb(vq));
	if(broken){
		__atomic_store_n(&blk->aborted,true,__ATOMIC_RELEASE);
		while(blk->requests){
			vblk_request*request=blk->requests;
			blk->requests=request->next;
			request->next=NULL;
			if(request->completed)continue;
			request->completed=true;
			request->completed_next=NULL;
			if(blk->completed_tail)blk->completed_tail->completed_next=request;
			else blk->completed_head=request;
			blk->completed_tail=request;
			request_done=true;
		}
	}
	spinlock_unlock_irqrestore(&blk->completion_lock,flags);
	if(broken)virtio_reset_device(vq->vdev);
	if(request_done&&sched_is_enabled())blk_queue_io_completion(&blk->completion_work);
	return true;
}

#ifdef CONFIG_FULL_SELFTEST
static virtio_blk*vblk_test_owned(gendisk*disk){
	virtio_blk*blk=disk?disk->private:NULL;
	if(!blk||&blk->disk!=disk||disk->ops!=&vblk_ops)return NULL;
	return blk;
}

int virtio_blk_test_hwkm_enable(gendisk*disk){
	virtio_blk*blk=vblk_test_owned(disk);
	return blk?virtio_blk_hwkm_enable(&blk->queue):ENODEV;
}

int virtio_blk_test_hwkm_disable(gendisk*disk){
	virtio_blk*blk=vblk_test_owned(disk);
	return blk?virtio_blk_hwkm_disable(&blk->queue):ENODEV;
}

int virtio_blk_test_hwkm_fail_evict(gendisk*disk,int error){
	virtio_blk*blk=vblk_test_owned(disk);
	return blk?virtio_blk_hwkm_fail_evict(&blk->queue,error):ENODEV;
}

bool virtio_blk_test_hwkm_stats(gendisk*disk,unsigned*programs,
	unsigned*duplicates,unsigned*evicts
){
	virtio_blk*blk=vblk_test_owned(disk);
	return blk&&virtio_blk_hwkm_stats(
		&blk->queue,programs,duplicates,evicts
	);
}

int virtio_blk_submit_selftest(virtio_queue*vq,bio*b,bool polling){
	virtio_device*vdev=vq?vq->vdev:NULL;
	virtio_device*saved;
	virtio_blk*blk;
	completion done;
	vblk_request*request;
	int r;
	if(!vdev||!b)RET(EINVAL);
	if(!(blk=zalloc(sizeof(*blk))))RET(ENOMEM);
	blk->vdev=vdev,blk->vq=vq;
	mutex_init(&blk->submit_lock,"virtio-blk-selftest-submit");
	spinlock_init(&blk->completion_lock);
	INIT_WORK(&blk->completion_work,vblk_completion_work);
	completion_init(&done,"virtio-blk-selftest-done");
	completion_init(&b->done,"virtio-blk-selftest-bio");
	b->private=&done,b->end_io=vblk_sync_end_io;
	saved=vdev->driver_data;
	vdev->driver_data=blk;
	virtio_queue_set_callback(vq,vblk_irq);
	request=vblk_submit_req(blk,b,VIRTIO_BLK_T_IN,&r);
	if(request){
		if(polling)r=vblk_poll_request(blk,request);
		else{
			while(wait_for_completion(&done)!=0)task_yield();
			while(wait_for_completion(&b->done)!=0)task_yield();
			r=b->status;
		}
	}
	virtio_queue_set_callback(vq,NULL);
	vdev->driver_data=saved;
	(void)flush_work(&blk->completion_work);
	free(blk);
	return r;
}

int virtio_blk_test_complete_then_break(
	virtio_queue*vq,bio*first,bio*second,
	virtio_blk_test_inject_fn inject,void*context,unsigned timeout_ms
){
	virtio_device*vdev=vq?vq->vdev:NULL;
	virtio_device*saved;
	virtio_blk*blk;
	vblk_request*request;
	uintn_t flags;
	bool unsafe=false,idle;
	int r,error;
	if(!vdev||!first||!second||!inject||!timeout_ms)RET(EINVAL);
	if(!(blk=zalloc(sizeof(*blk))))RET(ENOMEM);
	blk->vdev=vdev,blk->vq=vq;
	mutex_init(&blk->submit_lock,"virtio-blk-completion-selftest");
	spinlock_init(&blk->completion_lock);
	INIT_WORK(&blk->completion_work,vblk_completion_work);
	completion_init(&first->done,"virtio-blk-first-completion");
	completion_init(&second->done,"virtio-blk-second-completion");
	first->status=second->status=EINPROGRESS;
	saved=vdev->driver_data;
	vdev->driver_data=blk;
	virtio_queue_set_callback(vq,vblk_irq);
	request=vblk_submit_req(blk,first,VIRTIO_BLK_T_IN,&error);
	if(!request){r=error;goto cleanup;}
	request=vblk_submit_req(blk,second,VIRTIO_BLK_T_IN,&error);
	if(!request){
		r=error;
		inject(context);
		if(wait_for_completion_timeout(&first->done,timeout_ms)==ETIMEDOUT){
			unsafe=true;
			goto out;
		}
		goto cleanup;
	}
	inject(context);
	if(wait_for_completion_timeout(&first->done,timeout_ms)==ETIMEDOUT||
		wait_for_completion_timeout(&second->done,timeout_ms)==ETIMEDOUT){
		r=ETIMEDOUT;
		unsafe=true;
		goto out;
	}
	(void)flush_work(&blk->completion_work);
	flags=spinlock_lock_irqsave(&blk->completion_lock);
	idle=!blk->requests&&!blk->pending_count&&!blk->completed_head;
	spinlock_unlock_irqrestore(&blk->completion_lock,flags);
	r=idle&&first->status==EIO&&second->status==EIO?0:EIO;
cleanup:
	(void)flush_work(&blk->completion_work);
	flags=spinlock_lock_irqsave(&blk->completion_lock);
	idle=!blk->requests&&!blk->pending_count&&!blk->completed_head;
	spinlock_unlock_irqrestore(&blk->completion_lock,flags);
	if(!idle){
		r=ETIMEDOUT;
		unsafe=true;
		goto out;
	}
	virtio_queue_set_callback(vq,NULL);
	vdev->driver_data=saved;
out:
	if(!unsafe)free(blk);
	return r;
}
#endif

static void vblk_free(virtio_blk*blk){
	free(blk);
}

static void vblk_remove(virtio_device*vdev){
	virtio_blk*blk=vdev?vdev->driver_data:NULL;
	vblk_request*request,*next;
	int r;
	if(!blk)return;
	mutex_lock_uninterruptible(&blk->submit_lock);
	__atomic_store_n(&blk->removed,true,__ATOMIC_RELEASE);
	uintn_t lifetime_flags=spinlock_lock_irqsave(&blk->disk.lifetime_lock);
	blk->disk.removal_pending=true;
	spinlock_unlock_irqrestore(&blk->disk.lifetime_lock,lifetime_flags);
	lifetime_flags=spinlock_lock_irqsave(&blk->disk.lifetime_lock);
	blk->disk.removing=true;
	spinlock_unlock_irqrestore(&blk->disk.lifetime_lock,lifetime_flags);
	mutex_unlock(&blk->submit_lock);
	virtio_reset_device(vdev);
	virtio_synchronize_interrupts(vdev);
	flush_work(&blk->completion_work);
	if(blk->vq){
		virtio_queue_delete(blk->vq);
		blk->vq=NULL;
	}
	uintn_t flags=spinlock_lock_irqsave(&blk->completion_lock);
	request=blk->requests;
	blk->requests=NULL;
	blk->completed_head=blk->completed_tail=NULL;
	blk->pending_count=0;
	spinlock_unlock_irqrestore(&blk->completion_lock,flags);
	for(;request;request=next){
		next=request->next;
		bio_endio(request->bio,ENODEV);
		vblk_request_free(blk,request);
	}
	for(;;){
		unsigned in_flight;
		lifetime_flags=spinlock_lock_irqsave(&blk->disk.lifetime_lock);
		in_flight=blk->disk.in_flight;
		spinlock_unlock_irqrestore(&blk->disk.lifetime_lock,lifetime_flags);
		if(!in_flight)break;
		if(sched_is_enabled())task_yield();
		else cpu_relax();
	}
	r=del_disk(&blk->disk);
	if(r)log_warn("virtio-blk: disk removal deferred: %s",strerror(r));
	if(!r){
		vdev->driver_data=NULL;
		vblk_free(blk);
	}
}

static int vblk_read_config(virtio_device*vdev,size_t off,void*buf,size_t len){
	if(unlikely(!vdev->ops->read_config))RET(ENOTSUP);
	return vdev->ops->read_config(vdev,off,buf,len);
}

static void vblk_identity(virtio_blk*blk){
	uint8_t serial[20];
	bio_vec vector={.data=serial,.len=sizeof(serial)};
	bio request={.vecs=&vector,.vec_count=1,.bytes=sizeof(serial)};
	blk_disk_identity*identity=blk_disk_identity_get(&blk->disk);
	size_t length=sizeof(serial);
	if(!identity)return;
	strlcpy(identity->bus,"virtio",sizeof(identity->bus));
	if(blk->vdev->dev&&blk->vdev->dev->id[0]){
		if(strchr(blk->vdev->dev->id,':'))
			snprintf(identity->path,sizeof(identity->path),"pci-%s",blk->vdev->dev->id);
		else snprintf(identity->path,sizeof(identity->path),"virtio-%s",blk->vdev->dev->id);
		strlcpy(identity->controller,identity->path,sizeof(identity->controller));
	}
	if(vblk_submit_sync(blk,&request,VIRTIO_BLK_T_GET_ID)!=0)return;
	while(length&&(serial[length-1]==' '||!serial[length-1]))length--;
	if(length>=sizeof(identity->serial))length=sizeof(identity->serial)-1U;
	memcpy(identity->serial,serial,length),identity->serial[length]=0;
}

static int vblk_probe(virtio_device*vdev){
	virtio_blk*blk;
	uint64_t capacity;
	uint32_t block_size=BLOCK_SECTOR_SIZE;
	uint32_t physical_block_size;
	uint32_t minimum_io_size=0,optimal_io_size=0;
	uint32_t alignment_offset=0;
	uint32_t value=0,size_max=0,seg_max=0;
	uint16_t qsize;
	int r;
	uint64_t wanted=BIT(VIRTIO_BLK_F_SIZE_MAX)|BIT(VIRTIO_BLK_F_SEG_MAX)|
		BIT(VIRTIO_BLK_F_RO)|BIT(VIRTIO_BLK_F_BLK_SIZE)|BIT(VIRTIO_BLK_F_FLUSH)|
		BIT(VIRTIO_BLK_F_TOPOLOGY)|BIT(VIRTIO_BLK_F_DISCARD)|
		BIT(VIRTIO_BLK_F_SECURE_ERASE);
	if(unlikely(!vdev||vdev->device_id!=VIRTIO_ID_BLOCK))RET(EINVAL);
	if(unlikely(!(blk=zalloc(sizeof(*blk)))))RET(ENOMEM);
	blk->vdev=vdev;
	vdev->driver_data=blk;
	mutex_init(&blk->submit_lock,"virtio-blk-submit");
	spinlock_init(&blk->completion_lock);
	INIT_WORK(&blk->completion_work,vblk_completion_work);
	blk_io_completion_prepare();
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
	if(vdev->features&BIT(VIRTIO_BLK_F_SIZE_MAX)){
		if(unlikely((r=vblk_read_config(vdev,8,&size_max,sizeof(size_max)))!=0))goto fail;
		size_max=vblk_le32(size_max);
	}
	if(vdev->features&BIT(VIRTIO_BLK_F_SEG_MAX)){
		if(unlikely((r=vblk_read_config(vdev,12,&seg_max,sizeof(seg_max)))!=0))goto fail;
		seg_max=vblk_le32(seg_max);
	}
	if(vdev->features&BIT(VIRTIO_BLK_F_BLK_SIZE)){
		if(unlikely((r=vblk_read_config(vdev,20,&block_size,sizeof(block_size)))!=0))goto fail;
		block_size=vblk_le32(block_size);
	}
	physical_block_size=block_size;
	if(vdev->features&BIT(VIRTIO_BLK_F_TOPOLOGY)){
		uint8_t topology[8];
		uint64_t expanded,alignment,minimum,optimal;
		if(unlikely((r=vblk_read_config(vdev,VIRTIO_BLK_CFG_TOPOLOGY,
			topology,sizeof(topology)))!=0))goto fail;
		expanded=(uint64_t)block_size<<(topology[0]&0x1fU);
		alignment=(uint64_t)topology[1]*block_size;
		minimum=(uint64_t)(topology[2]|(topology[3]<<8))*block_size;
		optimal=(uint64_t)((uint32_t)topology[4]|((uint32_t)topology[5]<<8)|
			((uint32_t)topology[6]<<16)|((uint32_t)topology[7]<<24))*block_size;
		if(unlikely(topology[0]>15U||expanded>UINT_MAX||alignment>UINT_MAX||
			minimum>UINT_MAX||optimal>UINT_MAX)){
			log_warn("virtio-blk: invalid topology: physical exponent %u",topology[0]);
			r=EINVAL;
			goto fail;
		}
		physical_block_size=(uint32_t)expanded;
		alignment_offset=(uint32_t)alignment;
		minimum_io_size=(uint32_t)minimum;
		optimal_io_size=(uint32_t)optimal;
	}
	if(unlikely(!capacity||block_size<BLOCK_SECTOR_SIZE||block_size%BLOCK_SECTOR_SIZE)){
		log_warn("virtio-blk: invalid geometry: %"FMT_U64" sectors, logical block %u",
			capacity,block_size);
		r=EINVAL;
		goto fail;
	}
	qsize=vdev->ops->get_queue_size(vdev,0);
	if(unlikely(qsize<3)){
		r=ENOSPC;
		goto fail;
	}
	if(unlikely(!(blk->vq=virtio_queue_create(vdev,0,qsize)))){
		r=ENOMEM;
		goto fail;
	}
	qsize=blk->vq->size;
	blk_queue_init(&blk->queue);
	blk->queue.limits.max_segments=MIN(
		seg_max?:((unsigned)qsize-2U),(unsigned)qsize-2U
	);
	blk->queue.limits.max_segments=MIN(blk->queue.limits.max_segments,16U);
	blk->queue.limits.max_segment_size=size_max?:UINT32_MAX;
	uint64_t max_bytes=(uint64_t)blk->queue.limits.max_segments*
		blk->queue.limits.max_segment_size;
	max_bytes=MIN(max_bytes,(uint64_t)UINT32_MAX-1U);
	blk->queue.limits.max_sectors=max_bytes/BLOCK_SECTOR_SIZE;
	blk->queue.limits.logical_block_size=block_size;
	blk->queue.limits.physical_block_size=physical_block_size;
	blk->queue.queue_depth=MAX(1U,MIN(
		8U,((unsigned)qsize-2U)/(blk->queue.limits.max_segments+2U)
	));
	if(unlikely((r=vblk_alloc_index(&blk->index))!=0))goto fail_dma;
	vblk_disk_name(blk->disk.name,sizeof(blk->disk.name),blk->index);
	blk->disk.dev=makedev(VIRTIO_BLK_MAJOR,blk->index*VIRTIO_BLK_MINOR_STRIDE);
	blk->disk.capacity=capacity;
	blk->disk.logical_block_size=block_size;
	blk->disk.physical_block_size=physical_block_size;
	blk->disk.minimum_io_size=minimum_io_size;
	blk->disk.optimal_io_size=optimal_io_size;
	blk->disk.alignment_offset=alignment_offset;
	blk->disk.max_raw_io_bytes=MIN(max_bytes,VIRTIO_BLK_RAW_IO_SIZE);
	blk->disk.read_only=!!(vdev->features&BIT(VIRTIO_BLK_F_RO));
	if(vdev->features&BIT(VIRTIO_BLK_F_DISCARD)){
		if(vblk_read_config(vdev,VIRTIO_BLK_CFG_DISCARD_SECTORS,&value,sizeof(value))==0){
			uint32_t segments=0,alignment=0;
			if(!vblk_read_config(vdev,VIRTIO_BLK_CFG_DISCARD_SEGMENTS,&segments,sizeof(segments))&&
			   !vblk_read_config(vdev,VIRTIO_BLK_CFG_DISCARD_ALIGNMENT,&alignment,sizeof(alignment))){
				segments=vblk_le32(segments),alignment=vblk_le32(alignment);
				if(vblk_le32(value)&&segments&&alignment&&
				   alignment<=UINT_MAX/BLOCK_SECTOR_SIZE)
					vblk_normalize_discard(capacity,vblk_le32(value),segments,
						alignment,block_size,&blk->disk.max_discard_sectors,
						&blk->disk.discard_granularity);
			}
		}
	}
	if(vdev->features&BIT(VIRTIO_BLK_F_SECURE_ERASE)){
		if(vblk_read_config(vdev,VIRTIO_BLK_CFG_SECURE_SECTORS,&value,sizeof(value))==0){
			uint32_t segments=0,alignment=0;
			if(!vblk_read_config(vdev,VIRTIO_BLK_CFG_SECURE_SEGMENTS,&segments,sizeof(segments))&&
			   !vblk_read_config(vdev,VIRTIO_BLK_CFG_SECURE_ALIGNMENT,&alignment,sizeof(alignment))){
				segments=vblk_le32(segments),alignment=vblk_le32(alignment);
				if(vblk_le32(value)&&segments&&alignment&&
				   alignment<=UINT_MAX/BLOCK_SECTOR_SIZE)
					vblk_normalize_discard(capacity,vblk_le32(value),segments,
						alignment,block_size,&blk->disk.max_secure_erase_sectors,
						&blk->disk.secure_erase_granularity);
			}
		}
	}
	blk->disk.queue=&blk->queue;
	blk->disk.ops=&vblk_ops;
	blk->disk.private=blk;
	/* The transport calls this through virtio_queue_interrupt(). */
	virtio_queue_set_callback(blk->vq,vblk_irq);
	if(unlikely((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0))goto fail_dma;
	vblk_identity(blk);
	if(unlikely((r=add_disk(&blk->disk))!=0))goto fail_dma;
	log_info("%s: %"FMT_U64" sectors, logical block %u%s",
		blk->disk.name,capacity,block_size,blk->disk.read_only?", read-only":"");
	return 0;
fail_dma:
	virtio_reset_device(vdev);
fail_queue:
	if(blk->vq)virtio_queue_delete(blk->vq);
fail:
	blk_disk_identity_put(&blk->disk);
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
	.features=BIT(VIRTIO_BLK_F_SIZE_MAX)|BIT(VIRTIO_BLK_F_SEG_MAX)|
		BIT(VIRTIO_BLK_F_RO)|BIT(VIRTIO_BLK_F_BLK_SIZE)|BIT(VIRTIO_BLK_F_FLUSH)|
		BIT(VIRTIO_BLK_F_TOPOLOGY)|
		BIT(VIRTIO_BLK_F_DISCARD)|BIT(VIRTIO_BLK_F_SECURE_ERASE),
	.probe=vblk_probe,
	.remove=vblk_remove,
};

static void vblk_register(void){
	int r=virtio_register_driver(&vblk_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-blk: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(vblk_register);
