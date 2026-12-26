// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "dma-bounce"
#include "dma-private.h"
#include<errno.h>
#include<stdlib.h>
#include<kernel/mm/page.h>

/*
 * Drivers hand small buffers on their stack to a device. The pages of a stack
 * can be apart in memory, so one that crosses into the next page goes by way
 * of a page of its own.
 */
struct dma_bounce{
	device*dev;
	void*cpu,*copy;
	size_t size;
	dma_addr_t address;
	struct dma_bounce*next;
};

static spinlock bounce_lock=spinlock_initiator;
static dma_bounce*bounces;

bool dma_bounce_needed(const void*cpu,size_t size){
	uintn_t at=(uintn_t)cpu,first,second;
	size_t head=PAGE_SIZE-at%PAGE_SIZE;
	if(at<VIRT_VMALLOC_START||at>=VIRT_VMALLOC_END||size>PAGE_SIZE||size<=head)return false;
	first=mm_virt_to_phys(at),second=mm_virt_to_phys(at+head);
	return first!=UINTN_MAX&&second!=UINTN_MAX&&second!=first+head;
}

dma_bounce*dma_bounce_new(device*dev,void*cpu,size_t size,uint64_t mask){
	dma_bounce*b=malloc(sizeof(*b));
	if(!b)return NULL;
	*b=(dma_bounce){.dev=dev,.cpu=cpu,.size=size};
	b->copy=mm_mem_alloc_align_below(PAGE_SIZE,PAGE_SIZE,mask<UINTN_MAX?(uintn_t)mask:UINTN_MAX);
	if(!b->copy){
		free(b);
		return NULL;
	}
	/* Whatever the device leaves alone comes back as it was. */
	memcpy(b->copy,cpu,size);
	return b;
}

void*dma_bounce_copy(dma_bounce*b){return b->copy;}

#ifdef CONFIG_SELFTEST
device*dma_test_watched;
unsigned int dma_bounce_test_freed;
#endif

void dma_bounce_free(dma_bounce*b){
#ifdef CONFIG_SELFTEST
	if(b->dev==dma_test_watched)
		__atomic_add_fetch(&dma_bounce_test_freed,1,__ATOMIC_RELAXED);
#endif
	mm_mem_free(b->copy);
	free(b);
}

void dma_bounce_add(dma_bounce*b,dma_addr_t address){
	b->address=address;
	uintn_t flags=spinlock_lock_irqsave(&bounce_lock);
	b->next=bounces;
	__atomic_store_n(&bounces,b,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&bounce_lock,flags);
}

dma_bounce*dma_bounce_take(device*dev,dma_addr_t address){
	dma_bounce**at,*b;
	if(likely(!__atomic_load_n(&bounces,__ATOMIC_ACQUIRE)))return NULL;
	uintn_t flags=spinlock_lock_irqsave(&bounce_lock);
	for(at=&bounces;(b=*at)&&(b->dev!=dev||b->address!=address);at=&b->next);
	if(b)*at=b->next;
	spinlock_unlock_irqrestore(&bounce_lock,flags);
	return b;
}

void dma_bounce_copy_back(dma_bounce*b,dma_direction direction){
	if(direction!=DMA_TO_DEVICE)memcpy(b->cpu,b->copy,b->size);
}

void dma_bounce_finish(dma_bounce*b,dma_direction direction){
	dma_bounce_copy_back(b,direction);
	dma_bounce_free(b);
}

void dma_bounce_sync(device*dev,dma_addr_t address,size_t size,dma_direction direction,bool for_cpu){
	if(likely(!__atomic_load_n(&bounces,__ATOMIC_ACQUIRE))||
		direction==(for_cpu?DMA_TO_DEVICE:DMA_FROM_DEVICE))return;
	uintn_t flags=spinlock_lock_irqsave(&bounce_lock);
	for(dma_bounce*b=bounces;b;b=b->next){
		uint64_t offset=address-b->address;
		if(b->dev!=dev||address<b->address||offset>=b->size||size>b->size-offset)continue;
		if(for_cpu)memcpy((uint8_t*)b->cpu+offset,(uint8_t*)b->copy+offset,size);
		else memcpy((uint8_t*)b->copy+offset,(uint8_t*)b->cpu+offset,size);
		break;
	}
	spinlock_unlock_irqrestore(&bounce_lock,flags);
}
