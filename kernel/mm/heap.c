/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Memory management heap initialize
 *
 */

#define TAG "mm-heap"
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<errno.h>
#include<string.h>
#include<limits.h>
#include<readable.h>
#include<tlsf/tlsf.h>
#include<kernel/log.h>
#include<kernel/memory.h>
#include<kernel/kernel.h>
#include<kernel/spinlock.h>
#include<kernel/sections.h>

tlsf_t mm_global_pool=NULL;
static spinlock mm_pool_lock=spinlock_initiator;
static size_t heap_usage=0,heap_size=0;

void mm_add_heap(const char*name,uintn_t base,uintn_t size,uint32_t flags){
	mm_add_phy_mem_simple(name,MEM_HEAP,base,size,flags);
	tlsf_add_pool(mm_global_pool,(void*)base,size);
	heap_size+=size;
}

static size_t add_heap(memory_map*item){
	if(!item->flags.bits.readable||!item->flags.bits.writable)return 0;
	uintn_t base=round_up(item->base,PAGE_SIZE),off=base-item->base;
	size_t len=round_down(item->size+off,PAGE_SIZE);
	if(len<=0)return 0;
	uintn_t virt=mm_map_kernel_phy_block(base,len,item->type,item->flags);
	if(virt==0)r_log_error(0,"remap available memory bank 0x%"FMT_HN" failed: %s",base,strerr);
	mm_add_phy_mem_simple(item->name,MEM_HEAP,base,len,item->flags.num);
	if(!tlsf_add_pool(mm_global_pool,(void*)virt,len))return 0;
	heap_size+=len;
	return len;
}

void mm_mem_init(void){
	char buff[64];
	size_t size=0,add,i,ret;
	memory_map item;
	do{
		add=0,i=0;
		while(mm_get_phy_map_item(&item,MEM_AVAILABLE,i))
			if((ret=add_heap(&item))>0)add+=ret;
		size+=add;
	}while(add>0);
	PANIC_IF(size<MIN_MEMORY,"Memory too small to run kernel");
	log_info("initialized %"FMT_S" bytes (%s) memory",size,readable_float(buff,size));
}

bool mm_heap_is_initialized(void){
	return mm_global_pool!=NULL;
}

void mm_heap_init(void){
	if(unlikely(mm_global_pool))return;
	void*start=&setupheap_start;
	void*end=&setupheap_end;
	size_t size=end-start;
	mm_global_pool=tlsf_create_with_pool(start,size);
	PANIC_IF(!mm_global_pool,"Initialize kernel heap failed");
	heap_size+=size;
}

#define MEMDESC_MAGIC "XMEM"
typedef struct memdesc memdesc;
struct memdesc{
	char magic[4];
	uint32_t offset:24;
	uint32_t end:24;
	uint64_t size:48;
}cdecl_attr_packed;
static_assert(sizeof(memdesc)==16,"memdesc mismatch");

static memdesc*get_desc(void*buffer){
	return buffer?(buffer-sizeof(memdesc)):NULL;
}

void*mm_mem_alloc(size_t size){
	size_t ps=size+sizeof(memdesc)+4;
	if(unlikely(size<=0))EPRET(EINVAL);
	if(unlikely(ps>=BITMASK(48)))EPRET(ENOMEM);
	assert(mm_global_pool&&"Try to call when memory management not initialized");
	spinlock_lock(&mm_pool_lock);
	void*ret=tlsf_malloc(mm_global_pool,ps);
	spinlock_unlock(&mm_pool_lock);
	if(unlikely(!ret))return NULL;
	memdesc*desc=ret;
	void*buffer=ret+sizeof(memdesc);
	uint32_t*end=buffer+size;
	memcpy(desc->magic,MEMDESC_MAGIC,4);
	desc->offset=sizeof(memdesc);
	desc->size=ps,desc->end=4;
	memcpy(end,MEMDESC_MAGIC,4);
	heap_usage+=ps;
	return buffer;
}

void*mm_mem_alloc_align(size_t align,size_t size){
	size_t ps=size+sizeof(memdesc)+align+4;
	if(unlikely(align<=0||size<=0))EPRET(EINVAL);
	if(unlikely(align>=BITMASK(24)))EPRET(ENOMEM);
	if(unlikely(ps>=BITMASK(48)))EPRET(ENOMEM);
	assert(mm_global_pool&&"Try to call when memory management not initialized");
	spinlock_lock(&mm_pool_lock);
	void*ret=tlsf_malloc(mm_global_pool,ps);
	spinlock_unlock(&mm_pool_lock);
	if(unlikely(!ret))return NULL;
	uintn_t addr=(uintn_t)ret+sizeof(memdesc);
	void*buffer=(void*)round_up(addr,align);
	memdesc*desc=buffer-sizeof(memdesc);
	uint32_t*end=buffer+size;
	size_t offset=buffer-ret;
	assert(offset<=UINT32_MAX);
	memcpy(desc->magic,MEMDESC_MAGIC,4);
	desc->offset=offset,desc->size=ps;
	desc->end=align-offset+sizeof(memdesc)+4;
	memcpy(end,MEMDESC_MAGIC,4);
	heap_usage+=ps;
	return buffer;
}

void mm_mem_free(void*buffer){
	assert(buffer!=NULL&&"Try to free null pointer");
	assert(mm_global_pool&&"Try to call when memory management not initialized");
	memdesc*desc=get_desc(buffer);
	assert(desc!=NULL);
	assert(memcmp(desc->magic,MEMDESC_MAGIC,4)==0);
	void*start=buffer-desc->offset;
	uint32_t*end=start+desc->size-desc->end;
	assert(memcmp(end,MEMDESC_MAGIC,4)==0);
	spinlock_lock(&mm_pool_lock);
	tlsf_free(mm_global_pool,start);
	spinlock_unlock(&mm_pool_lock);
}

void*mm_mem_realloc(void*buffer,size_t size){
	if(unlikely(!buffer))return mm_mem_alloc(size);
	assert(false);
	assert(mm_global_pool&&"Try to call when memory management not initialized");
	spinlock_lock(&mm_pool_lock);
	void*ret=tlsf_realloc(mm_global_pool,buffer,size);
	spinlock_unlock(&mm_pool_lock);
	return ret;
}

void*mm_mem_alloc_pages(size_t pages){
	return mm_mem_alloc_align(PAGE_SIZE,pages*PAGE_SIZE);
}
