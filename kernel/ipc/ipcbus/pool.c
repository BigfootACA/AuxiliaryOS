/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS receive pools
 *
 * Physically contiguous pinned memory: the kernel writes it through its
 * own linear mapping, from the sender's context, and the receiver maps the
 * same pages read only. A message is copied once, from the sender's buffer
 * to where the receiver reads it.
 */
#define TAG "ipcbus"
#include"ipcbus-private.h"

static unsigned pool_order(uint32_t size){
	unsigned order=0;
	while(((size_t)PAGE_SIZE<<order)<size)order++;
	return order;
}

int ipcbus_pool_init(ipcbus_pool*pool,uint32_t size){
	uintn_t base;
	uint32_t slots;
	memzero(pool,sizeof(*pool));
	if(!size)size=IPCBUS_POOL_DEFAULT;
	if(size<IPCBUS_POOL_MIN||size>IPCBUS_POOL_MAX||(size&(size-1)))return EINVAL;
	if(size<PAGE_SIZE)size=PAGE_SIZE;
	slots=size/IPCBUS_SLOT_BYTES;
	if(slots<IPCBUS_SLOTS_MIN)slots=IPCBUS_SLOTS_MIN;
	if(slots>IPCBUS_SLOTS_MAX)slots=IPCBUS_SLOTS_MAX;
	if(!(pool->desc=zalloc(sizeof(*pool->desc)*slots)))return ENOMEM;
	if(!(pool->region=mm_pinned_alloc(pool_order(size)))){
		free(pool->desc);
		pool->desc=NULL;
		return ENOMEM;
	}
	/*
	 * Writing it needs a kernel address. Where the linear map does not
	 * cover all of RAM, as on 32 bit arm, the pages may have none.
	 */
	base=(uintn_t)mm_pinned_data(pool->region);
	if(!base||base==UINTN_MAX){
		ipcbus_pool_fini(pool);
		return ENOMEM;
	}
	pool->base=(uint8_t*)base;
	pool->size=size;
	pool->ndesc=slots;
	// stale bytes from a previous owner of these pages must not show
	memzero(pool->base,size);
	return 0;
}

void ipcbus_pool_fini(ipcbus_pool*pool){
	if(pool->desc){
		for(uint32_t i=0;i<pool->ndesc;i++)free(pool->desc[i].files);
		free(pool->desc);
	}
	// a mapping that is still alive holds its own reference
	if(pool->region)mm_pinned_unref(pool->region);
	memzero(pool,sizeof(*pool));
}

uint32_t ipcbus_msg_size(size_t len,uint16_t nfiles){
	size_t size=sizeof(struct ipcbus_msg_hdr)+round_up((size_t)nfiles*sizeof(int32_t),8)+len;
	if(len>IPCBUS_PAYLOAD_MAX)return 0;
	return (uint32_t)round_up(size,IPCBUS_ALIGN);
}

static ipcbus_desc*take_desc_locked(ipcbus_pool*pool,uint32_t off,uint32_t size){
	ipcbus_desc*d=&pool->desc[pool->dhead];
	d->off=off;
	d->size=size;
	// handles carry the generation, 0 is never a valid one
	if(!++d->gen)d->gen=1;
	d->state=IPCBUS_DESC_FILL;
	d->type=0;
	d->cookie=0;
	d->sub=NULL;
	d->pending=NULL;
	d->nfiles=0;
	d->q=(ipcbus_qnode){.kind=IPCBUS_Q_DESC};
	pool->dhead=(pool->dhead+1)%pool->ndesc;
	pool->dused++;
	pool->used+=size;
	pool->head=off+size==pool->size?0:off+size;
	return d;
}

ipcbus_desc*ipcbus_pool_alloc_locked(ipcbus_pool*pool,uint32_t size){
	ipcbus_desc*pad;
	uint32_t end;
	if(!size||size>pool->size/2)return NULL;
	// a wrap may need a padding descriptor as well
	if(pool->dused+2>pool->ndesc||pool->used+size>pool->size)return NULL;
	if(!pool->used)pool->head=pool->tail=0;
	if(pool->head<pool->tail)
		return pool->tail-pool->head>=size?take_desc_locked(pool,pool->head,size):NULL;
	end=pool->size-pool->head;
	if(end>=size)return take_desc_locked(pool,pool->head,size);
	if(pool->tail<size)return NULL;
	// the end is too short: give it to a padding entry and start over at 0
	pad=take_desc_locked(pool,pool->head,end);
	pad->state=IPCBUS_DESC_FREE;
	return take_desc_locked(pool,0,size);
}

void ipcbus_pool_free_locked(ipcbus_pool*pool,ipcbus_desc*d){
	d->state=IPCBUS_DESC_FREE;
	d->sub=NULL;
	d->pending=NULL;
	while(pool->dused){
		ipcbus_desc*oldest=&pool->desc[pool->dtail];
		if(oldest->state!=IPCBUS_DESC_FREE)break;
		pool->used-=oldest->size;
		pool->tail=oldest->off+oldest->size==pool->size?0:oldest->off+oldest->size;
		pool->dtail=(pool->dtail+1)%pool->ndesc;
		pool->dused--;
	}
	if(!pool->used)pool->head=pool->tail=0;
}

uint32_t ipcbus_pool_handle(const ipcbus_pool*pool,const ipcbus_desc*d){
	return ((uint32_t)d->gen<<16)|(uint32_t)(d-pool->desc);
}

// only a message the receiver was given can be released by it
ipcbus_desc*ipcbus_pool_find_locked(ipcbus_pool*pool,uint32_t handle){
	uint32_t index=handle&0xFFFFU;
	ipcbus_desc*d;
	if(index>=pool->ndesc)return NULL;
	d=&pool->desc[index];
	if(d->gen!=(uint16_t)(handle>>16)||d->state!=IPCBUS_DESC_HELD)return NULL;
	return d;
}
