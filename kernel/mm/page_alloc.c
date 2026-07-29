/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Buddy physical page allocator
 *
 * Free blocks of 2^order pages are kept on per order lists. A block is merged
 * with its buddy (the block reached by flipping bit `order` of the page frame
 * number) whenever both are free, which keeps large contiguous runs available
 * without scanning.
 *
 * Only pages that were explicitly handed over by mm_page_add_range() ever
 * carry PAGE_FLAG_FREE, so a buddy that belongs to a different memory bank, or
 * to no bank at all, can never be merged by accident.
 *
 */

#define TAG "mm-page"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<readable.h>
#include<list.h>
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/memory.h>
#include<kernel/spinlock.h>
#include<kernel/page.h>

page*mem_map=NULL;
uintn_t mem_map_start_pfn=0;
uintn_t mem_map_end_pfn=0;

/*
 * Free blocks per order. A list_queue rather than a bare list head: the
 * queue keeps a tail pointer, so putting a block back is O(1) instead of the
 * walk-to-the-end list_obj_add() does. Splitting a high order block returns
 * one block per order, so that walk was paid up to ten times per allocation.
 *
 * FIFO order is kept deliberately. Handing back the most recently freed block
 * would be friendlier to the cache, but it also recycles memory fast enough
 * to turn a latent use-after-free elsewhere into a crash, so that is a change
 * to make on its own once the tree is known clean.
 */
static list_queue free_area[MAX_ORDER];
static size_t free_pages_count=0;
static size_t total_pages_count=0;
static spinlock page_lock=spinlock_initiator;

/*
 * Guards page->refcount only.
 *
 * A copy-on-write page is shared between address spaces that have different
 * mm->locks, so the reference count cannot be protected by either of them. It
 * gets its own lock rather than page_lock, because page_ref_dec() has to be
 * callable while deciding whether to free the page.
 */
static spinlock refcount_lock=spinlock_initiator;

int page_ref_inc(page*p){
	int r;
	if(unlikely(!p))return 0;
	spinlock_lock(&refcount_lock);
	r=++p->refcount;
	spinlock_unlock(&refcount_lock);
	return r;
}

int page_ref_dec(page*p){
	int r;
	if(unlikely(!p))return 0;
	spinlock_lock(&refcount_lock);
	r=--p->refcount;
	spinlock_unlock(&refcount_lock);
	return r;
}

int page_ref_read(page*p){
	int r;
	if(unlikely(!p))return 0;
	spinlock_lock(&refcount_lock);
	r=p->refcount;
	spinlock_unlock(&refcount_lock);
	return r;
}

size_t mm_page_free_count(void){
	return free_pages_count;
}

size_t mm_page_total_count(void){
	return total_pages_count;
}

/*
 * Build the frame array. The range it has to cover is the union of every
 * MEM_AVAILABLE entry; anything outside that is firmware, mmio or the kernel
 * image and never reaches this allocator.
 */
void mm_page_init(void){
	size_t i,bytes;
	memory_map item;
	uintn_t lo=UINTN_MAX,hi=0,base,end,phys,virt;
	memory_map_flags flags={.num=MEM_FLAG_RW};
	if(unlikely(mem_map))return;
	for(i=0;mm_get_phy_map_item(&item,MEM_AVAILABLE,i);i++){
		if(!item.flags.bits.readable||!item.flags.bits.writable)continue;
		base=round_up(item.base,PAGE_SIZE);
		end=round_down(item.base+item.size,PAGE_SIZE);
		if(base>=end)continue;
		if(base<lo)lo=base;
		if(end>hi)hi=end;
	}
	PANIC_IF(lo>=hi,"No usable physical memory found");
	mem_map_start_pfn=lo>>PAGE_SIZE_BITS;
	mem_map_end_pfn=hi>>PAGE_SIZE_BITS;
	bytes=(mem_map_end_pfn-mem_map_start_pfn)*sizeof(page);
	/*
	 * mem_map is megabytes for any real amount of RAM, so it cannot come
	 * out of the early pool. Carve it from physical memory and reserve it.
	 */
	phys=mm_early_reserve_phys("mem_map",bytes,PAGE_SIZE);
	PANIC_IF(phys==0,"Cannot reserve %"FMT_S" bytes for mem_map",bytes);
	virt=mm_map_kernel_phy_block(phys,round_up(bytes,PAGE_SIZE),MEM_KERNEL,flags);
	PANIC_IF(virt==0,"Cannot map mem_map: %s",strerr);
	mem_map=(page*)virt;
	memzero(mem_map,bytes);
	log_debug(
		"mem_map covers pfn 0x%"FMT_HN" - 0x%"FMT_HN" (%"FMT_S" bytes)",
		mem_map_start_pfn,mem_map_end_pfn,bytes
	);
}

// is this block's buddy free and of the same order? page_lock must be held
static page*find_buddy(page*p,unsigned order){
	page*b;
	uintn_t pfn=page_to_pfn(p),bpfn=pfn^(UL(1)<<order);
	if(unlikely(bpfn<mem_map_start_pfn))return NULL;
	if(unlikely(bpfn+(UL(1)<<order)>mem_map_end_pfn))return NULL;
	if(unlikely(!(b=pfn_to_page(bpfn))))return NULL;
	// a page that was never handed to us has no PAGE_FLAG_FREE, so it stays put
	if(!has_bit(b->flags,PAGE_FLAG_FREE))return NULL;
	if(b->order!=order)return NULL;
	return b;
}

// put a block on its free list, merging upwards. page_lock must be held
static void free_block_locked(page*p,unsigned order){
	page*b;
	uintn_t pfn,bpfn;
	while(order<MAX_ORDER-1){
		if(!(b=find_buddy(p,order)))break;
		// take the buddy off its list and coalesce
		list_queue_remove(&free_area[order],&b->node);
		b->flags&=~PAGE_FLAG_FREE;
		pfn=page_to_pfn(p),bpfn=page_to_pfn(b);
		// the merged block starts at whichever half comes first
		if(bpfn<pfn)p=b;
		order++;
	}
	p->order=order;
	p->flags|=PAGE_FLAG_FREE;
	p->refcount=0;
	p->cache=NULL;
	p->freelist=NULL;
	/*
	 * At the head, not the tail. A free list is an unordered bag, so
	 * nothing depends on which block comes back; prepending is O(1) where
	 * list_obj_add walks to the end, and it hands the most recently freed
	 * block out first, which is the one still in cache. Splitting a high
	 * order block does one of these per order, so the walk was paid up to
	 * ten times per allocation.
	 */
	list_queue_push(&free_area[order],&p->node);
}

void mm_page_add_range(uintn_t phys,size_t len){
	uintn_t base,end,pfn;
	unsigned order;
	size_t added=0;
	page*p;
	base=round_up(phys,PAGE_SIZE);
	end=round_down(phys+len,PAGE_SIZE);
	if(unlikely(base>=end))return;
	if(unlikely(!mem_map))return;
	spinlock_lock(&page_lock);
	for(pfn=base>>PAGE_SIZE_BITS;pfn<(end>>PAGE_SIZE_BITS);){
		if(unlikely(!(p=pfn_to_page(pfn)))){
			pfn++;
			continue;
		}
		/*
		 * Give back the largest block that is both aligned at this pfn
		 * and still inside the range, so the free lists start out with
		 * big contiguous runs instead of a pile of order 0 pages.
		 */
		order=0;
		while(
			order+1<MAX_ORDER&&
			(pfn&((UL(1)<<(order+1))-1))==0&&
			pfn+(UL(1)<<(order+1))<=(end>>PAGE_SIZE_BITS)
		)order++;
		free_block_locked(p,order);
		free_pages_count+=UL(1)<<order;
		total_pages_count+=UL(1)<<order;
		added+=UL(1)<<order;
		pfn+=UL(1)<<order;
	}
	spinlock_unlock(&page_lock);
	log_verbose(
		"added %"FMT_S" pages at 0x%"FMT_HN" - 0x%"FMT_HN,
		added,base,end
	);
}

page*alloc_pages(unsigned order){
	unsigned cur;
	page*p,*half;
	list*l;
	if(unlikely(order>=MAX_ORDER))EPRET(EINVAL);
	spinlock_lock(&page_lock);
	// find the smallest free block that can satisfy the request
	for(cur=order;cur<MAX_ORDER;cur++)
		if((l=free_area[cur].head))goto found;
	spinlock_unlock(&page_lock);
	EPRET(ENOMEM);
	found:
	p=container_of(l,page,node);
	list_queue_remove(&free_area[cur],&p->node);
	p->flags&=~PAGE_FLAG_FREE;
	// split the block down, returning each unused upper half to its list
	while(cur>order){
		cur--;
		half=p+(UL(1)<<cur);
		half->order=cur;
		half->flags|=PAGE_FLAG_FREE;
		half->refcount=0;
		list_queue_push(&free_area[cur],&half->node);
	}
	p->order=order;
	p->flags=PAGE_FLAG_HEAD;
	p->refcount=1;
	p->cache=NULL;
	p->freelist=NULL;
	p->inuse=0;
	p->objects=0;
	free_pages_count-=UL(1)<<order;
	spinlock_unlock(&page_lock);
	return p;
}

void free_pages(page*p,unsigned order){
	if(unlikely(!p))return;
	if(WARN_ON(order>=MAX_ORDER))return;
	if(WARN_ON(has_bit(p->flags,PAGE_FLAG_FREE)))return;
	spinlock_lock(&page_lock);
	p->flags&=~(PAGE_FLAG_HEAD|PAGE_FLAG_SLAB);
	free_block_locked(p,order);
	free_pages_count+=UL(1)<<order;
	spinlock_unlock(&page_lock);
}

void mm_page_dump(void){
	char buff[64];
	unsigned order;
	size_t total=0,n;
	int cnt[MAX_ORDER];
	/*
	 * Snapshot under the lock and log afterwards. Logging allocates, and
	 * an allocation takes page_lock, so logging while holding it
	 * deadlocks the cpu against itself.
	 */
	spinlock_lock(&page_lock);
	for(order=0;order<MAX_ORDER;order++)
		cnt[order]=(int)free_area[order].count;
	spinlock_unlock(&page_lock);
	for(order=0;order<MAX_ORDER;order++){
		if(cnt[order]<=0)continue;
		n=(size_t)cnt[order]*(UL(1)<<order);
		total+=n;
		log_info(
			"order %2u: %5d blocks, %"FMT_S" pages (%s)",
			order,cnt[order],n,readable_float(buff,n*PAGE_SIZE)
		);
	}
	log_info(
		"%"FMT_S" of %"FMT_S" pages free (%s)",
		total,total_pages_count,readable_float(buff,total*PAGE_SIZE)
	);
}
