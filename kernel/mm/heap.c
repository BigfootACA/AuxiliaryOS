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

// register a pool with tlsf and account for it, taking mm_pool_lock
static bool add_pool(void*virt,size_t len){
	bool ok;
	spinlock_lock(&mm_pool_lock);
	ok=tlsf_add_pool(mm_global_pool,virt,len)!=NULL;
	if(likely(ok))heap_size+=len;
	spinlock_unlock(&mm_pool_lock);
	return ok;
}

void mm_add_heap(const char*name,uintn_t base,uintn_t size,uint32_t flags){
	uintn_t virt;
	memory_map_flags mf={.num=flags};
	mm_add_phy_mem_simple(name,MEM_HEAP,base,size,flags);
	/*
	 * base is physical, so it has to be translated before tlsf can touch
	 * it. Pre MMU that is the identity, but this is public API.
	 */
	virt=mm_map_kernel_phy_block(base,size,MEM_HEAP,mf);
	if(unlikely(virt==0)){
		log_error("remap heap %s at 0x%"FMT_HN" failed: %s",name?:"?",base,strerr);
		return;
	}
	if(unlikely(!add_pool((void*)virt,size)))
		log_error("add heap %s at 0x%"FMT_HN" to the pool failed",name?:"?",base);
}

static size_t add_heap(memory_map*item){
	if(!item->flags.bits.readable||!item->flags.bits.writable)return 0;
	uintn_t base=round_up(item->base,PAGE_SIZE),off=base-item->base;
	// off is trimmed off the front of the region, so it shrinks the length
	size_t len=round_down(item->size-off,PAGE_SIZE);
	if(len<=0)return 0;
	uintn_t virt=mm_map_kernel_phy_block(base,len,item->type,item->flags);
	if(virt==0)r_log_error(0,"remap available memory bank 0x%"FMT_HN" failed: %s",base,strerr);
	mm_add_phy_mem_simple(item->name,MEM_HEAP,base,len,item->flags.num);
	if(!add_pool((void*)virt,len))return 0;
	return len;
}

void mm_mem_init(void){
	char buff[64];
	size_t size=0,add,i,ret;
	memory_map item;
	do{
		add=0;
		/*
		 * The index has to advance: a bank that cannot be turned into
		 * heap (read only, or a failed remap) stays MEM_AVAILABLE, and
		 * refetching index 0 forever used to hang the kernel here with
		 * no log and no panic. The outer loop rescans from zero, so
		 * entries whose index shifted are still picked up.
		 */
		for(i=0;mm_get_phy_map_item(&item,MEM_AVAILABLE,i);i++)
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
	/*
	 * tlsf_create_with_pool() returns a valid control block even when its
	 * internal tlsf_add_pool() failed, so add the pool separately to be
	 * able to tell an unusable setup heap apart from a working one.
	 */
	mm_global_pool=tlsf_create(start);
	PANIC_IF(!mm_global_pool,"Initialize kernel heap failed");
	PANIC_IF(
		!tlsf_add_pool(
			mm_global_pool,
			start+tlsf_size(),
			size-tlsf_size()
		),"Initialize kernel heap pool failed"
	);
	heap_size+=size-tlsf_size();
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

// payload size recorded in a descriptor, see the layout notes in mm_mem_alloc
static size_t desc_payload(memdesc*desc){
	return (size_t)desc->size-desc->offset-desc->end;
}

/*
 * Layout of one allocation:
 *
 *   [ padding ][ memdesc ][ payload ][ "XMEM" ][ padding ]
 *   ^ tlsf block start    ^ returned pointer
 *
 * desc->offset is the distance from the tlsf block start to the returned
 * pointer, desc->size the whole tlsf block and desc->end the distance from
 * the end of the block back to the trailing magic.
 */
void*mm_mem_alloc(size_t size){
	size_t ps;
	if(unlikely(size==0))EPRET(EINVAL);
	// validate the request before adding overhead, the sum can wrap
	if(unlikely(size>=BITMASK(48)-sizeof(memdesc)-4))EPRET(ENOMEM);
	ps=size+sizeof(memdesc)+4;
	assert(mm_global_pool&&"Try to call when memory management not initialized");
	spinlock_lock(&mm_pool_lock);
	void*ret=tlsf_malloc(mm_global_pool,ps);
	if(likely(ret))heap_usage+=ps;
	spinlock_unlock(&mm_pool_lock);
	if(unlikely(!ret))return NULL;
	memdesc*desc=ret;
	void*buffer=ret+sizeof(memdesc);
	uint32_t*end=buffer+size;
	memcpy(desc->magic,MEMDESC_MAGIC,4);
	desc->offset=sizeof(memdesc);
	desc->size=ps,desc->end=4;
	memcpy(end,MEMDESC_MAGIC,4);
	return buffer;
}

void*mm_mem_alloc_align(size_t align,size_t size){
	size_t ps;
	if(unlikely(align==0||size==0))EPRET(EINVAL);
	// round_up() only works for powers of two
	if(unlikely((align&(align-1))!=0))EPRET(EINVAL);
	if(unlikely(align>=BITMASK(24)))EPRET(ENOMEM);
	if(unlikely(size>=BITMASK(48)-sizeof(memdesc)-align-4))EPRET(ENOMEM);
	ps=size+sizeof(memdesc)+align+4;
	assert(mm_global_pool&&"Try to call when memory management not initialized");
	spinlock_lock(&mm_pool_lock);
	void*ret=tlsf_malloc(mm_global_pool,ps);
	if(likely(ret))heap_usage+=ps;
	spinlock_unlock(&mm_pool_lock);
	if(unlikely(!ret))return NULL;
	uintn_t addr=(uintn_t)ret+sizeof(memdesc);
	void*buffer=(void*)round_up(addr,align);
	memdesc*desc=buffer-sizeof(memdesc);
	uint32_t*end=buffer+size;
	size_t offset=buffer-ret;
	// offset is a 24 bit field, not a 32 bit one
	assert(offset<BITMASK(24));
	memcpy(desc->magic,MEMDESC_MAGIC,4);
	desc->offset=offset,desc->size=ps;
	desc->end=align-offset+sizeof(memdesc)+4;
	memcpy(end,MEMDESC_MAGIC,4);
	return buffer;
}

void mm_mem_free(void*buffer){
	// ISO C requires free(NULL) to be a no-op and cleanup paths rely on it
	if(unlikely(!buffer))return;
	assert(mm_global_pool&&"Try to call when memory management not initialized");
	memdesc*desc=get_desc(buffer);
	assert(desc!=NULL);
	assert(memcmp(desc->magic,MEMDESC_MAGIC,4)==0);
	void*start=buffer-desc->offset;
	uint32_t*end=start+desc->size-desc->end;
	assert(memcmp(end,MEMDESC_MAGIC,4)==0);
	spinlock_lock(&mm_pool_lock);
	if(likely(heap_usage>=desc->size))heap_usage-=desc->size;
	tlsf_free(mm_global_pool,start);
	spinlock_unlock(&mm_pool_lock);
}

void*mm_mem_realloc(void*buffer,size_t size){
	void*ret;
	size_t old;
	memdesc*desc;
	if(unlikely(!buffer))return mm_mem_alloc(size);
	if(unlikely(size==0)){
		mm_mem_free(buffer);
		return NULL;
	}
	/*
	 * tlsf_realloc() cannot be used directly: buffer points past the
	 * memdesc header (and past the alignment padding), so tlsf would
	 * decode the header bytes as a block header. It also would not move
	 * the trailing magic, so the next free would trip its assert.
	 */
	desc=get_desc(buffer);
	assert(memcmp(desc->magic,MEMDESC_MAGIC,4)==0);
	old=desc_payload(desc);
	if(unlikely(!(ret=mm_mem_alloc(size))))return NULL;
	memcpy(ret,buffer,MIN(old,size));
	mm_mem_free(buffer);
	return ret;
}

size_t mm_get_heap_size(void){
	return heap_size;
}

size_t mm_get_heap_usage(void){
	return heap_usage;
}

void*mm_mem_alloc_pages(size_t pages){
	return mm_mem_alloc_align(PAGE_SIZE,pages*PAGE_SIZE);
}
