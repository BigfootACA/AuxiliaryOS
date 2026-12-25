/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Slab object allocator
 *
 * Objects are carved out of single pages taken from the buddy allocator. The
 * struct page of a slab records which cache it belongs to, so freeing needs
 * only the object pointer: virt_to_page() finds the page, the page names the
 * cache. That is why allocations carry no header, and why an allocation with
 * an alignment requirement can simply be handed a whole aligned block instead
 * of being padded.
 *
 * Free objects are threaded into a singly linked list stored inside the free
 * objects themselves, so an empty slab costs nothing beyond its page.
 *
 */

#define TAG "mm-slab"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<stdio.h>
#include<readable.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/page.h>

/*
 * Objects larger than this come straight from the buddy allocator, so a slab
 * always fits in one page and virt_to_page() on any object always lands on
 * the page that owns it.
 */
#define SLAB_MAX_SIZE 2048
#define SLAB_MIN_SIZE 16
#define SLAB_MIN_SHIFT 4
#define SLAB_CLASSES 8 // 16, 32, 64, 128, 256, 512, 1024, 2048

struct kmem_cache{
	list node;
	char name[32];
	// object size after alignment, what one object really costs
	size_t size;
	size_t align;
	unsigned objects;
	// slabs with at least one free object
	list_queue partial;
	// slabs with every object handed out
	list_queue full;
	size_t nr_slabs;
	size_t nr_active;
	spinlock lock;
};

static kmem_cache size_cache[SLAB_CLASSES];
static list*all_caches=NULL;
static spinlock cache_list_lock=spinlock_initiator;
static bool slab_ready=false;
static size_t slab_bytes=0;

static bool slab_object_index(
	kmem_cache*c,page*p,void*obj,size_t*index
){
	uintn_t base,addr,off;
	if(unlikely(!c||!p||!obj||!index))return false;
	base=(uintn_t)page_to_virt(p);
	addr=(uintn_t)obj;
	if(unlikely(addr<base||addr>=base+PAGE_SIZE))return false;
	off=addr-base;
	if(unlikely(off%c->size!=0))return false;
	*index=off/c->size;
	return *index<c->objects&&*index<PAGE_SLAB_BITMAP_WORDS*64;
}

bool mm_slab_is_ready(void){
	return slab_ready;
}

static void cache_setup(kmem_cache*c,const char*name,size_t size,size_t align){
	memzero(c,sizeof(kmem_cache));
	if(align<sizeof(void*))align=sizeof(void*);
	strlcpy(c->name,name,sizeof(c->name));
	c->align=align;
	c->size=round_up(size,align);
	c->objects = MIN(PAGE_SIZE / c->size, PAGE_SLAB_BITMAP_WORDS * 64);
	c->lock=(spinlock)spinlock_initiator;
	spinlock_lock(&cache_list_lock);
	list_obj_add(&all_caches,&c->node);
	spinlock_unlock(&cache_list_lock);
}

void mm_slab_init(void){
	char name[32];
	size_t i,size;
	if(unlikely(slab_ready))return;
	for(i=0;i<SLAB_CLASSES;i++){
		size=SLAB_MIN_SIZE<<i;
		snprintf(name,sizeof(name),"kmalloc-%"FMT_S,size);
		cache_setup(&size_cache[i],name,size,size<16?16:16);
	}
	slab_ready=true;
	log_debug("slab caches ready, %d size classes",SLAB_CLASSES);
}

// Allocate and publish a fresh slab. The buddy allocator may reclaim or invoke
// OOM handling, so it must never run while the cache lock is held.
static page*slab_grow(kmem_cache*c,uint32_t alloc_flags){
	unsigned i;
	void*base,*obj;
	page*p;
	uintn_t flags;
	if(unlikely(!(p=alloc_pages_flags(0,alloc_flags))))return NULL;
	base=page_to_virt(p);
	p->flags|=PAGE_FLAG_SLAB;
	p->cache=c;
	p->inuse=0;
	p->objects=c->objects;
	memzero(p->slab_bitmap,sizeof(p->slab_bitmap));
	// thread every object onto the free list, in address order
	p->freelist=base;
	for(i=0;i+1<c->objects;i++){
		obj=base+(size_t)i*c->size;
		*(void**)obj=base+(size_t)(i+1)*c->size;
	}
	*(void**)(base+(size_t)(c->objects-1)*c->size)=NULL;
	flags=spinlock_lock_irqsave(&c->lock);
	list_queue_push(&c->partial,&p->node);
	c->nr_slabs++;
	slab_bytes+=PAGE_SIZE;
	spinlock_unlock_irqrestore(&c->lock,flags);
	return p;
}

void*kmem_cache_alloc_flags(kmem_cache*c,uint32_t alloc_flags){
	list*l;
	page*p;
	void*obj;
	size_t index;
	uint64_t bit;
	uintn_t flags;
	if(unlikely(!c))EPRET(EINVAL);
	retry:
	flags=spinlock_lock_irqsave(&c->lock);
	if(!(l=c->partial.head)){
		spinlock_unlock_irqrestore(&c->lock,flags);
		if(unlikely(!slab_grow(c,alloc_flags))){
			errno=ENOMEM;
			return NULL;
		}
		goto retry;
	}else p=container_of(l,page,node);
	obj=p->freelist;
	if(unlikely(!obj)){
		// a slab on the partial list with no free object is a bug
		spinlock_unlock_irqrestore(&c->lock,flags);
		EPRET(EFAULT);
	}
	if(unlikely(!slab_object_index(c,p,obj,&index))){
		spinlock_unlock_irqrestore(&c->lock,flags);
		EPRET(EFAULT);
	}
	bit=ULL(1)<<(index%64);
	if(unlikely(p->slab_bitmap[index/64]&bit)){
		spinlock_unlock_irqrestore(&c->lock,flags);
		EPRET(EFAULT);
	}
	p->freelist=*(void**)obj;
	p->slab_bitmap[index/64]|=bit;
	p->inuse++;
	c->nr_active++;
	// a slab with nothing left moves off the partial list
	if(!p->freelist){
		list_queue_remove(&c->partial,&p->node);
		list_queue_push(&c->full,&p->node);
	}
	spinlock_unlock_irqrestore(&c->lock,flags);
	return obj;
}

void*kmem_cache_alloc(kmem_cache*c){
	return kmem_cache_alloc_flags(c,MM_ALLOC_DEFAULT);
}

void kmem_cache_free(kmem_cache*c,void*obj){
	page*p;
	bool was_full;
	size_t index;
	uint64_t bit;
	uintn_t flags;
	if(unlikely(!c||!obj))return;
	if(WARN_ON(!(p=virt_to_page(obj))))return;
	flags=spinlock_lock_irqsave(&c->lock);
	if(unlikely(p->cache!=c||!has_bit(p->flags,PAGE_FLAG_SLAB)||!slab_object_index(c,p,obj,&index))){
		spinlock_unlock_irqrestore(&c->lock,flags);
		WARN_ON(true);
		return;
	}
	bit=ULL(1)<<(index%64);
	if(unlikely(!(p->slab_bitmap[index/64]&bit)||p->inuse==0||c->nr_active==0)){
		spinlock_unlock_irqrestore(&c->lock,flags);
		WARN_ON(true);
		return;
	}
	was_full=p->freelist==NULL;
	*(void**)obj=p->freelist;
	p->freelist=obj;
	p->slab_bitmap[index/64]&=~bit;
	p->inuse--;
	c->nr_active--;
	if(was_full){
		list_queue_remove(&c->full,&p->node);
		list_queue_push(&c->partial,&p->node);
	}
	/*
	* Give a completely free slab back to the buddy allocator so that a
	* burst of small allocations does not permanently hold pages that a
	* later large allocation needs.
	*/
	if(p->inuse==0){
		list_queue_remove(&c->partial,&p->node);
		p->cache=NULL;
		p->freelist=NULL;
		p->flags&=~PAGE_FLAG_SLAB;
		if(c->nr_slabs>0)c->nr_slabs--;
		if(slab_bytes>=PAGE_SIZE)slab_bytes-=PAGE_SIZE;
		spinlock_unlock_irqrestore(&c->lock,flags);
		free_page(p);
		return;
	}
	spinlock_unlock_irqrestore(&c->lock,flags);
}

kmem_cache*kmem_cache_create(const char*name,size_t size,size_t align){
	kmem_cache*c;
	if(unlikely(!name||size==0))EPRET(EINVAL);
	if(unlikely(size>SLAB_MAX_SIZE))EPRET(EINVAL);
	if (unlikely(align > PAGE_SIZE))
		EPRET(EINVAL);
	if(unlikely(!(c=mm_slab_alloc(sizeof(kmem_cache)))))EPRET(ENOMEM);
	cache_setup(c,name,size,align);
	return c;
}

// smallest size class that fits, or NULL when the request needs whole pages
static kmem_cache*size_to_cache(size_t size){
	size_t i;
	if(unlikely(size==0||size>SLAB_MAX_SIZE))return NULL;
	for(i=0;i<SLAB_CLASSES;i++)
		if(size<=(size_t)(SLAB_MIN_SIZE<<i))
			return &size_cache[i];
	return NULL;
}

// how many buddy orders it takes to hold size bytes
static unsigned size_to_order(size_t size){
	unsigned order=0;
	size_t pages=round_up(size,PAGE_SIZE)/PAGE_SIZE;
	while((UL(1)<<order)<pages)order++;
	return order;
}

// what an allocation of size bytes takes: its size class, or whole pages
size_t mm_slab_alloc_size(size_t size){
	kmem_cache*c;
	if(!size)return 0;
	if((c=size_to_cache(size)))return c->size;
	return PAGE_SIZE<<size_to_order(size);
}

void*mm_slab_alloc_flags(size_t size,uint32_t alloc_flags){
	page*p;
	unsigned order;
	kmem_cache*c;
	if(unlikely(size==0))EPRET(EINVAL);
	if((c=size_to_cache(size)))return kmem_cache_alloc_flags(c,alloc_flags);
	// too big for a slab, hand out whole pages
	order=size_to_order(size);
	if(unlikely(order>=MAX_ORDER))EPRET(ENOMEM);
	if(unlikely(!(p=alloc_pages_flags(order,alloc_flags)))){
		errno=ENOMEM;
		return NULL;
	}
	return page_to_virt(p);
}

void*mm_slab_alloc(size_t size){
	return mm_slab_alloc_flags(size,MM_ALLOC_DEFAULT);
}

void mm_slab_free(void*ptr){
	page*p;
	if(unlikely(!ptr))return;
	if(WARN_ON(!(p=virt_to_page(ptr))))return;
	if(WARN_ON(has_bit(p->flags,PAGE_FLAG_FILECACHE)))return;
	if(has_bit(p->flags,PAGE_FLAG_SLAB)){
		kmem_cache_free(p->cache,ptr);
		return;
	}
	// a plain page allocation, the pointer must be the block start
	if(WARN_ON(!has_bit(p->flags,PAGE_FLAG_HEAD)))return;
	if(WARN_ON(page_to_virt(p)!=ptr))return;
	free_pages(p,p->order);
}

size_t mm_slab_size(void*ptr){
	page*p;
	if(unlikely(!ptr))return 0;
	if(unlikely(!(p=virt_to_page(ptr))))return 0;
	if(has_bit(p->flags,PAGE_FLAG_FILECACHE))return 0;
	if(has_bit(p->flags,PAGE_FLAG_SLAB))return p->cache->size;
	if(!has_bit(p->flags,PAGE_FLAG_HEAD))return 0;
	return PAGE_SIZE<<p->order;
}

void mm_slab_dump(void){
	list*l;
	size_t i,n=0;
	struct{
		const char*name;
		size_t size;
		size_t slabs;
		size_t active;
		unsigned objects;
	}snap[32];
	/*
	* Snapshot first: logging allocates, and an allocation takes a cache
	* lock, so logging while holding one can deadlock the cpu against
	* itself.
	*/
	spinlock_lock(&cache_list_lock);
	if((l=list_first(all_caches)))do{
		container_val(c,l,kmem_cache,node);
		if(c->nr_slabs==0&&c->nr_active==0)continue;
		if(n>=ARRAYLEN(snap))break;
		snap[n].name=c->name;
		snap[n].size=c->size;
		snap[n].objects=c->objects;
		snap[n].slabs=c->nr_slabs;
		snap[n].active=c->nr_active;
		n++;
	}while((l=list_next(l)));
	spinlock_unlock(&cache_list_lock);
for(i=0;i<n;i++)log_debug(
		"cache %-16s size %5"FMT_S" objects/slab %3u "
		"slabs %4"FMT_S" active %6"FMT_S,
		snap[i].name,snap[i].size,snap[i].objects,
		snap[i].slabs,snap[i].active
	);
}
