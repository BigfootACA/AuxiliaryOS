/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * VirtIO split virtqueue
 */

#define TAG "virtio-ring"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/soc/dma.h>
#include<kernel/mm/memory.h>
#include<kernel/virtio/virtio.h>
#include<platform.h>
#include<kernel/virtio/virtio-internal.h>
#include<kernel/core/device-handoff.h>

static bool valid_queue_size(uint16_t size){
	return size&&!(size&(size-1));
}

static bool size_mul(size_t a,size_t b,size_t*out){
	if(a&&b>SIZE_MAX/a)return false;
	*out=a*b;
	return true;
}

static bool size_add(size_t a,size_t b,size_t*out){
	if(b>SIZE_MAX-a)return false;
	*out=a+b;
	return true;
}

static bool ring_sizes(uint16_t n,size_t*desc,size_t*avail,size_t*used){
	size_t a,b;
	if(!size_mul(sizeof(struct virtio_vring_desc),n,desc))return false;
	if(!size_mul(sizeof(uint16_t),n,&a))return false;
	if(!size_add(sizeof(struct virtio_vring_avail),a,avail)||!size_add(*avail,sizeof(uint16_t),avail))return false;
	if(!size_mul(sizeof(struct virtio_vring_used_elem),n,&b))return false;
	if(!size_add(sizeof(struct virtio_vring_used),b,used)||!size_add(*used,sizeof(uint16_t),used))return false;
	return true;
}

static bool legacy_ring_layout(
	uint16_t n,size_t*desc,size_t*avail,size_t*used,size_t*used_offset,
	size_t*total
){
	size_t first,aligned;
	if(!ring_sizes(n,desc,avail,used))return false;
	if(!size_add(*desc,*avail,&first))return false;
	if(first>SIZE_MAX-(PAGE_SIZE-1U))return false;
	aligned=(first+PAGE_SIZE-1U)&~(PAGE_SIZE-1U);
	if(!size_add(aligned,*used,total))return false;
	*used_offset=aligned;
	return true;
}

static void sync_desc_for_device(struct virtio_split_queue*sq){
	if(sq->rings_coherent){
		mem_barrier();
		return;
	}
	dma_sync_single_for_device(sq->pub.vdev?sq->pub.vdev->dev:NULL,sq->desc_dma,sq->desc_size,DMA_TO_DEVICE);
}

static void sync_avail_for_device(struct virtio_split_queue*sq){
	if(sq->rings_coherent){
		mem_barrier();
		return;
	}
	dma_sync_single_for_device(sq->pub.vdev?sq->pub.vdev->dev:NULL,sq->avail_dma,sq->avail_size,DMA_TO_DEVICE);
}

static void sync_used_for_cpu(struct virtio_split_queue*sq){
	if(sq->rings_coherent){
		mem_barrier();
		return;
	}
	dma_sync_single_for_cpu(sq->pub.vdev?sq->pub.vdev->dev:NULL,sq->used_dma,sq->used_size,DMA_FROM_DEVICE);
}

static virtio_queue*virtio_queue_create_impl(virtio_device*vdev,uint16_t index,uint16_t size){
	struct virtio_split_queue*sq;
	uint16_t max;
	size_t used_offset=0;
	int r;
	if(unlikely(!vdev||!vdev->ops||!vdev->ops->setup_queue))EPRET(EINVAL);
	if(!size){
		if(unlikely(!vdev->ops->get_queue_size))EPRET(EINVAL);
		size=vdev->ops->get_queue_size(vdev,index);
	}
	if(vdev->ops->get_queue_size)max=vdev->ops->get_queue_size(vdev,index);
	else max=size;
	if(unlikely(!valid_queue_size(size)||!max||size>max))EPRET(EINVAL);
	if(unlikely(!(sq=zalloc(sizeof(*sq)))))EPRET(ENOMEM);
	spinlock_init(&sq->lock);
	sq->pub.vdev=vdev,sq->pub.index=index,sq->pub.size=size,sq->pub.priv=sq;
	sq->size=size;
	if(vdev->legacy){
		if(unlikely(!legacy_ring_layout(
			size,&sq->desc_size,&sq->avail_size,&sq->used_size,
			&used_offset,&sq->ring_size
		))){
			r=EOVERFLOW;
			goto fail;
		}
	}else if(unlikely(!ring_sizes(size,&sq->desc_size,&sq->avail_size,&sq->used_size))){
		r=EOVERFLOW;
		goto fail;
	}
	sq->state=kvzalloc(sizeof(*sq->state)*size);
	if(unlikely(!sq->state)){
		r=ENOMEM;
		goto fail;
	}
	if(vdev->legacy){
		sq->ring=dma_alloc_coherent(vdev->dev,sq->ring_size,&sq->ring_dma);
		if(unlikely(!sq->ring)){
			r=ENOMEM;
			goto fail;
		}
		sq->desc=sq->ring;
		sq->avail=(struct virtio_vring_avail*)((uint8_t*)sq->ring+sq->desc_size);
		sq->used=(struct virtio_vring_used*)((uint8_t*)sq->ring+used_offset);
		sq->desc_dma=sq->ring_dma;
		sq->avail_dma=sq->ring_dma+sq->desc_size;
		sq->used_dma=sq->ring_dma+used_offset;
	}else{
		sq->desc=dma_alloc_coherent(vdev->dev,sq->desc_size,&sq->desc_dma);
		if(unlikely(!sq->desc)){
			r=ENOMEM;
			goto fail;
		}
		sq->avail=dma_alloc_coherent(vdev->dev,sq->avail_size,&sq->avail_dma);
		if(unlikely(!sq->avail)){
			r=ENOMEM;
			goto fail;
		}
		sq->used=dma_alloc_coherent(vdev->dev,sq->used_size,&sq->used_dma);
		if(unlikely(!sq->used)){
			r=ENOMEM;
			goto fail;
		}
	}
	sq->rings_coherent=vdev->legacy?
		dma_is_coherent_allocation(vdev->dev,sq->ring_dma,sq->ring_size):
		dma_is_coherent_allocation(vdev->dev,sq->desc_dma,sq->desc_size)&&
		dma_is_coherent_allocation(vdev->dev,sq->avail_dma,sq->avail_size)&&
		dma_is_coherent_allocation(vdev->dev,sq->used_dma,sq->used_size);
	for(uint16_t i=0;i<size;i++){
		sq->desc[i].next=virtio_cpu_to_le16(i+1);
		sq->desc[i].flags=0;
	}
	sq->desc[size-1].next=virtio_cpu_to_le16(VIRTIO_QUEUE_NO_DESC);
	sq->free_head=0,sq->num_free=size;
	if(unlikely((r=vdev->ops->setup_queue(vdev,index,size,sq->desc_dma,sq->avail_dma,sq->used_dma))!=0))goto fail;
	spinlock_lock(&sq->lock);
	sq->pub.next=vdev->queues;
	vdev->queues=&sq->pub;
	spinlock_unlock(&sq->lock);
	return &sq->pub;
fail:
	if(sq->ring)dma_free_coherent(vdev->dev,sq->ring_size,sq->ring,sq->ring_dma);
	else{
		if(sq->used)dma_free_coherent(vdev->dev,sq->used_size,sq->used,sq->used_dma);
		if(sq->avail)dma_free_coherent(vdev->dev,sq->avail_size,sq->avail,sq->avail_dma);
		if(sq->desc)dma_free_coherent(vdev->dev,sq->desc_size,sq->desc,sq->desc_dma);
	}
	kvfree(sq->state);
	free(sq);
	EPRET(r);
}

virtio_queue*virtio_queue_create(virtio_device*vdev,uint16_t index,uint16_t size){
	int error=device_handoff_mutation_begin();
	if(error)EPRET(error);
	if(!size&&vdev&&vdev->ops&&vdev->ops->get_queue_size)size=vdev->ops->get_queue_size(vdev,index);
	virtio_queue*queue;
	// make do with a shorter ring if memory is fragmented, as vring_create_virtqueue() does
	while(
		!(queue=virtio_queue_create_impl(vdev,index,size))&&errno==ENOMEM&&
		!vdev->legacy&&size*sizeof(struct virtio_vring_desc)>PAGE_SIZE
	)size/=2;
	device_handoff_mutation_end();
	return queue;
}

static void virtio_queue_delete_impl(virtio_queue*vq){
	struct virtio_split_queue*sq=virtio_split(vq);
	virtio_queue**it;
	if(!vq||!sq)return;
	if(vq->vdev&&vq->vdev->ops&&vq->vdev->ops->del_queue)
		vq->vdev->ops->del_queue(vq->vdev,vq->index);
	if(vq->vdev){
		for(it=&vq->vdev->queues;*it&&*it!=vq;it=&(*it)->next);
		if(*it)*it=vq->next;
	}
	for(uint16_t i=0;i<sq->size;i++)if(sq->state[i].mapped){
		if(sq->state[i].owned_mapping)
			dma_unmap_single(vq->vdev?vq->vdev->dev:NULL,sq->state[i].dma,sq->state[i].length,sq->state[i].dir);
		else dma_sync_single_for_cpu(
			vq->vdev?vq->vdev->dev:NULL,sq->state[i].dma,
			sq->state[i].length,sq->state[i].dir
		);
	}
	if(sq->ring)dma_free_coherent(
		vq->vdev?vq->vdev->dev:NULL,sq->ring_size,sq->ring,sq->ring_dma
	);
	else{
		if(sq->used)dma_free_coherent(vq->vdev?vq->vdev->dev:NULL,sq->used_size,sq->used,sq->used_dma);
		if(sq->avail)dma_free_coherent(vq->vdev?vq->vdev->dev:NULL,sq->avail_size,sq->avail,sq->avail_dma);
		if(sq->desc)dma_free_coherent(vq->vdev?vq->vdev->dev:NULL,sq->desc_size,sq->desc,sq->desc_dma);
	}
	kvfree(sq->state);
	free(sq);
}

void virtio_queue_delete(virtio_queue*vq){
	int error=device_handoff_mutation_begin();
	if(error){
		errno=error;
		return;
	}
	virtio_queue_delete_impl(vq);
	device_handoff_mutation_end();
}

int virtio_queue_add(virtio_queue*vq,const virtio_sg*sg,size_t count,void*cookie){
	struct virtio_split_queue*sq=virtio_split(vq);
	uint16_t head,prev=VIRTIO_QUEUE_NO_DESC;
	size_t allocated=0;
	uintn_t flags;
	if(unlikely(!sq||!sg||!count||count>UINT16_MAX))RET(EINVAL);
	for(size_t i=0;i<count;i++)
		if(unlikely(!sg[i].addr||!sg[i].length||sg[i].length>UINT32_MAX))RET(EINVAL);
	flags=spinlock_lock_irqsave(&sq->lock);
	if(vq->vdev&&__atomic_load_n(&vq->vdev->handoff_closed,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&sq->lock,flags);
		return EBUSY;
	}
	if(unlikely(sq->broken||count>sq->num_free)){
		spinlock_unlock_irqrestore(&sq->lock,flags);
		RET(ENOSPC);
	}
	head=sq->free_head;
	for(size_t i=0;i<count;i++){
		uint16_t id=sq->free_head;
		uint16_t next=virtio_le16_to_cpu(sq->desc[id].next);
		dma_direction dir=sg[i].device_writes?DMA_FROM_DEVICE:DMA_TO_DEVICE;
		dma_addr_t dma;
		bool owned_mapping=!sg[i].dma_mapped;
		if(sg[i].dma_mapped)dma=sg[i].dma;
		else dma=dma_map_single(vq->vdev?vq->vdev->dev:NULL,sg[i].addr,sg[i].length,dir);
		if(unlikely(dma==UINT64_MAX)){
			uint16_t undo=head;
			while(allocated--){
				uint16_t undo_next=sq->state[undo].chain_next;
				if(sq->state[undo].mapped&&sq->state[undo].owned_mapping)
					dma_unmap_single(vq->vdev?vq->vdev->dev:NULL,sq->state[undo].dma,sq->state[undo].length,sq->state[undo].dir);
				sq->state[undo].mapped=false;
				sq->state[undo].owned_mapping=false;
				sq->state[undo].head=false;
				sq->state[undo].cookie=NULL;
				sq->state[undo].chain_head=VIRTIO_QUEUE_NO_DESC;
				sq->state[undo].chain_next=VIRTIO_QUEUE_NO_DESC;
				sq->state[undo].chain_length=0;
				sq->desc[undo].flags=0;
				sq->desc[undo].next=virtio_cpu_to_le16(sq->free_head);
				sq->free_head=undo,sq->num_free++;
				undo=undo_next;
			}
			spinlock_unlock_irqrestore(&sq->lock,flags);
			RET(EFAULT);
		}
		sq->free_head=next;
		sq->num_free--;
		sq->desc[id].addr=virtio_cpu_to_le64(dma);
		sq->desc[id].len=virtio_cpu_to_le32(sg[i].length);
		sq->desc[id].flags=virtio_cpu_to_le16(
			(i+1<count?VIRTIO_DESC_F_NEXT:0)|
			(sg[i].device_writes?VIRTIO_DESC_F_WRITE:0)
		);
		sq->desc[id].next=virtio_cpu_to_le16(i+1<count?sq->free_head:0);
		sq->state[id].cookie=i?NULL:cookie;
		sq->state[id].dma=dma;
		sq->state[id].length=sg[i].length;
		sq->state[id].chain_head=head;
		sq->state[id].chain_next=i+1U<count?sq->free_head:VIRTIO_QUEUE_NO_DESC;
		sq->state[id].chain_length=(uint16_t)count;
		sq->state[id].dir=dir;
		sq->state[id].mapped=true;
		sq->state[id].owned_mapping=owned_mapping;
		if(sg[i].dma_mapped)
			dma_sync_single_for_device(vq->vdev?vq->vdev->dev:NULL,dma,sg[i].length,dir);
		sq->state[id].head=i==0;
		allocated++;
		if(prev!=VIRTIO_QUEUE_NO_DESC)sq->desc[prev].next=virtio_cpu_to_le16(id);
		prev=id;
	}
	sync_desc_for_device(sq);
	mem_barrier();
	sq->avail->ring[sq->avail_idx%sq->size]=virtio_cpu_to_le16(head);
	mem_barrier();
	sq->avail_idx++;
	sq->avail->idx=virtio_cpu_to_le16(sq->avail_idx);
	sync_avail_for_device(sq);
	spinlock_unlock_irqrestore(&sq->lock,flags);
	return 0;
}

bool virtio_queue_kick(virtio_queue*vq){
	struct virtio_split_queue*sq=virtio_split(vq);
	if(unlikely(!sq||!vq->vdev||!vq->vdev->ops||!vq->vdev->ops->notify_queue))return false;
	uintn_t irq_flags=spinlock_lock_irqsave(&sq->lock);
	if(__atomic_load_n(&vq->vdev->handoff_closed,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&sq->lock,irq_flags);
		return false;
	}
	mem_barrier();
	sync_used_for_cpu(sq);
	spinlock_unlock_irqrestore(&sq->lock,irq_flags);
	/*
	 * A transport may synchronously call the queue callback.  Drop the
	 * queue lock and always notify so a NO_NOTIFY transition cannot lose the
	 * final kick.
	 */
	vq->vdev->ops->notify_queue(vq->vdev,vq->index);
	return true;
}

static bool free_chain(struct virtio_split_queue*sq,uint16_t head,uint32_t*write_length){
	uint16_t id=head;
	uint16_t count;
	uint64_t writable=0;
	if(head>=sq->size||!sq->state[head].head||!sq->state[head].mapped)
		goto broken;
	count=sq->state[head].chain_length;
	if(!count||count>sq->size)goto broken;
	for(uint16_t i=0;i<count;i++){
		struct virtio_desc_state*state;
		if(id>=sq->size)goto broken;
		state=&sq->state[id];
		if(!state->mapped||state->chain_head!=head||
		   state->chain_length!=count||state->head!=(i==0))goto broken;
		if(state->dir==DMA_FROM_DEVICE){
			if(state->length>UINT32_MAX-writable)writable=UINT32_MAX;
			else writable+=state->length;
		}
		if(i+1U<count){
			if(state->chain_next>=sq->size)goto broken;
			id=state->chain_next;
		}else if(state->chain_next!=VIRTIO_QUEUE_NO_DESC)goto broken;
	}
	if(write_length)*write_length=(uint32_t)MIN(writable,(uint64_t)UINT32_MAX);
	id=head;
	for(uint16_t i=0;i<count;i++){
		uint16_t next=sq->state[id].chain_next;
		if(sq->state[id].mapped){
			if(sq->state[id].owned_mapping)
				dma_unmap_single(sq->pub.vdev?sq->pub.vdev->dev:NULL,sq->state[id].dma,sq->state[id].length,sq->state[id].dir);
			else dma_sync_single_for_cpu(
				sq->pub.vdev?sq->pub.vdev->dev:NULL,sq->state[id].dma,
				sq->state[id].length,sq->state[id].dir
			);
			sq->state[id].mapped=false;
		}
		sq->state[id].owned_mapping=false;
		sq->state[id].cookie=NULL;
		sq->state[id].head=false;
		sq->state[id].chain_head=VIRTIO_QUEUE_NO_DESC;
		sq->state[id].chain_next=VIRTIO_QUEUE_NO_DESC;
		sq->state[id].chain_length=0;
		sq->desc[id].flags=0;
		sq->desc[id].next=virtio_cpu_to_le16(sq->free_head);
		sq->free_head=id;
		sq->num_free++;
		id=next;
	}
	return true;
broken:
	sq->broken=true;
	return false;
}

static void virtio_queue_break(struct virtio_split_queue*sq){
	sq->broken=true;
}

void*virtio_queue_get_buf(virtio_queue*vq,uint32_t*length){
	struct virtio_split_queue*sq=virtio_split(vq);
	struct virtio_vring_used_elem*elem;
	uint16_t used_idx,head;
	void*cookie;
	uint32_t write_length=0,used_length,used_head;
	uintn_t flags;
	if(length)*length=0;
	if(unlikely(!sq))return NULL;
	flags=spinlock_lock_irqsave(&sq->lock);
	if(unlikely(sq->broken)){
		spinlock_unlock_irqrestore(&sq->lock,flags);
		return NULL;
	}
	sync_used_for_cpu(sq);
	used_idx=virtio_le16_to_cpu(sq->used->idx);
	if(sq->last_used_idx==used_idx){
		spinlock_unlock_irqrestore(&sq->lock,flags);
		return NULL;
	}
	mem_barrier();
	elem=&sq->used->ring[sq->last_used_idx%sq->size];
	used_head=virtio_le32_to_cpu(elem->id);
	if(unlikely(used_head>=sq->size)){
		virtio_queue_break(sq);
		spinlock_unlock_irqrestore(&sq->lock,flags);
		return NULL;
	}
	head=(uint16_t)used_head;
	if(unlikely(!sq->state[head].head||!sq->state[head].mapped)){
		virtio_queue_break(sq);
		spinlock_unlock_irqrestore(&sq->lock,flags);
		return NULL;
	}
	cookie=sq->state[head].cookie;
	used_length=virtio_le32_to_cpu(elem->len);
	if(!free_chain(sq,head,&write_length)){
		spinlock_unlock_irqrestore(&sq->lock,flags);
		return NULL;
	}
	if(length)*length=MIN(used_length,write_length);
	sq->last_used_idx++;
	spinlock_unlock_irqrestore(&sq->lock,flags);
	return cookie;
}

void*virtio_queue_detach_unused(virtio_queue*vq){
	struct virtio_split_queue*sq=virtio_split(vq);
	void*cookie=NULL;
	uintn_t flags;
	if(!sq)return NULL;
	flags=spinlock_lock_irqsave(&sq->lock);
	virtio_queue_break(sq);
	for(uint16_t i=0;i<sq->size&&!cookie;i++){
		void*held=sq->state[i].cookie;
		if(sq->state[i].head&&free_chain(sq,i,NULL))cookie=held;
	}
	spinlock_unlock_irqrestore(&sq->lock,flags);
	return cookie;
}

void virtio_queue_set_callback(virtio_queue*vq,bool(*callback)(virtio_queue*vq)){
	struct virtio_split_queue*sq=virtio_split(vq);
	uintn_t flags;
	if(!sq)return;
	flags=spinlock_lock_irqsave(&sq->lock);
	vq->callback=callback;
	spinlock_unlock_irqrestore(&sq->lock,flags);
}

void virtio_queue_disable_cb(virtio_queue*vq){
	struct virtio_split_queue*sq=virtio_split(vq);
	uintn_t flags;
	if(!sq)return;
	flags=spinlock_lock_irqsave(&sq->lock);
	sq->callback_disabled=true;
	spinlock_unlock_irqrestore(&sq->lock,flags);
}

bool virtio_queue_enable_cb(virtio_queue*vq){
	struct virtio_split_queue*sq=virtio_split(vq);
	bool pending;
	uintn_t flags;
	if(!sq)return true;
	flags=spinlock_lock_irqsave(&sq->lock);
	sync_used_for_cpu(sq);
	sq->callback_disabled=false;
	if(sq->broken){
		spinlock_unlock_irqrestore(&sq->lock,flags);
		return true;
	}
	pending=sq->last_used_idx!=virtio_le16_to_cpu(sq->used->idx);
	spinlock_unlock_irqrestore(&sq->lock,flags);
	return !pending;
}

bool virtio_queue_interrupt(virtio_queue*vq){
	struct virtio_split_queue*sq=virtio_split(vq);
	bool(*callback)(virtio_queue*vq)=NULL;
	bool pending;
	uintn_t flags;
	if(unlikely(!sq))return false;
	flags=spinlock_lock_irqsave(&sq->lock);
	sync_used_for_cpu(sq);
	pending=sq->last_used_idx!=virtio_le16_to_cpu(sq->used->idx);
	if(pending&&!sq->callback_disabled)callback=vq->callback;
	spinlock_unlock_irqrestore(&sq->lock,flags);
	if(callback)return callback(vq);
	return pending&&!sq->callback_disabled;
}

size_t virtio_queue_num_free(virtio_queue*vq){
	struct virtio_split_queue*sq=virtio_split(vq);
	size_t ret=0;
	uintn_t flags;
	if(!sq)return 0;
	flags=spinlock_lock_irqsave(&sq->lock);
	ret=sq->num_free;
	spinlock_unlock_irqrestore(&sq->lock,flags);
	return ret;
}

bool virtio_queue_is_broken(virtio_queue*vq){
	struct virtio_split_queue*sq=virtio_split(vq);
	bool broken;
	uintn_t flags;
	if(!sq)return true;
	flags=spinlock_lock_irqsave(&sq->lock);
	broken=sq->broken;
	spinlock_unlock_irqrestore(&sq->lock,flags);
	return broken;
}
