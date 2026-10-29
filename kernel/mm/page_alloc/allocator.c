/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Buddy block allocation, release, compaction completion, and diagnostics.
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
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/page.h>
#include<kernel/mm/oom.h>
#include<kernel/mm/cache.h>
#include"page-allocator-private.h"
#include"page-range-private.h"
#include<kernel/mm/page-range.h>
#include<kernel/mm/inventory.h>

void mm_page_compact_abort(void){
	uintn_t flags=spinlock_lock_irqsave(&page_lock);
	compact_active=false;
	compact_start_pfn=compact_end_pfn=0;
	spinlock_unlock_irqrestore(&page_lock,flags);
}

// Stamp every page in a free block so compaction can classify tails in O(1).
void mark_free_block_locked(page*p,unsigned order){
	size_t i,count=UL(1)<<order;
	mm_inventory_write_begin();
	spinlock_lock(&refcount_lock);
	for(i=0;i<count;i++){
		p[i].properties|=PAGE_PROP_MANAGED;
		p[i].flags=i?PAGE_FLAG_FREE_TAIL:PAGE_FLAG_FREE;
		p[i].refcount=0;
		p[i].order=i?0:order;
		p[i].cache=NULL;
		p[i].freelist=NULL;
		memzero(p[i].slab_bitmap,sizeof(p[i].slab_bitmap));
		p[i].owner_mm=NULL;
		p[i].owner_va=0;
		p[i].inuse=0;
		p[i].objects=0;
		p[i].user_mappings=p[i].user_executable_mappings=0;
		p[i].kernel_executable_mappings=0;
	}
	spinlock_unlock(&refcount_lock);
	mm_inventory_write_end();
}

// put a block on its free list, merging upwards. page_lock must be held
void mm_page_free_block_locked(page*p,unsigned order){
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
	mark_free_block_locked(p,order);
	page_poison_fill(p,order);
	list_queue_push(&free_area[order],&p->node);
}

void mm_page_add_range(uintn_t phys,size_t len){
	uintn_t base,end,pfn;
	unsigned order;
	size_t added=0;
	page*p;
	uintn_t flags;
	base=round_up(phys,PAGE_SIZE);
	end=round_down(phys+len,PAGE_SIZE);
	if(unlikely(base>=end))return;
	if(unlikely(!mem_map))return;
	flags=spinlock_lock_irqsave(&page_lock);
	for(pfn=base>>PAGE_SIZE_BITS;pfn<(end>>PAGE_SIZE_BITS);){
		if(unlikely(!(p=mm_pfn_to_page_any(pfn)))){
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
			pfn+(UL(1)<<(order+1))<=(end>>PAGE_SIZE_BITS)&&
			mm_pfn_to_page_any(pfn+(UL(1)<<(order+1))-1)&&
			mm_pfn_to_page_any(pfn+(UL(1)<<(order+1))-1)->section_id==p->section_id
		)order++;
		mm_page_free_block_locked(p,order);
		free_pages_count+=UL(1)<<order;
		total_pages_count+=UL(1)<<order;
		added+=UL(1)<<order;
		pfn+=UL(1)<<order;
	}
	update_watermarks_locked();
	spinlock_unlock_irqrestore(&page_lock,flags);
	log_verbose(
		"added %"FMT_S" pages at 0x%"FMT_HN" - 0x%"FMT_HN,
		added,base,end
	);
}

static page*alloc_pages_locked(
	unsigned order,enum mm_watermark_level level,uint32_t flags,uintn_t max_pfn
){
	unsigned cur,pass,passes=has_bit(flags,MM_ALLOC_MOVABLE)?2U:1U;
	/* The hotplug pass walks every free block to find none when there is no hotplug memory. */
	unsigned first=passes==2U&&!mm_page_hotplug_registered()?1U:0U;
	page*p,*half;
	list*l;
	struct page_fault_report report={0};
	bool bad=false;
	size_t need=UL(1)<<order,mark;
	if(!has_bit(flags,MM_ALLOC_RESERVE)){
		switch(level){
			case MM_WMARK_MIN:mark=page_watermarks.min;break;
			case MM_WMARK_LOW:mark=page_watermarks.low;break;
			case MM_WMARK_HIGH:mark=page_watermarks.high;break;
			default:return NULL;
		}
		if(free_pages_count<need||free_pages_count-need<mark)return NULL;
	}else if(free_pages_count<need)return NULL;
	/* Movable users prefer hotplug memory. Kernel allocations never use it. */
	for(pass=first;pass<passes;pass++)for(cur=order;cur<MAX_ORDER;cur++)
		for(l=free_area[cur].head;l;l=list_next(l)){
			bool hotplug;
			p=container_of(l,page,node);
			hotplug=has_bit(p->properties,PAGE_PROP_HOTPLUG);
			if(has_bit(flags,MM_ALLOC_MOVABLE)){
				if((pass==0&&!hotplug)||(pass==1&&hotplug))continue;
			}else if(hotplug)continue;
			if(page_to_pfn(p)>max_pfn-need)continue;
			if(block_overlaps_compaction(p,cur))continue;
			goto found;
		}
	return NULL;
	found:
	/*
	 * The head of a free list must be free. If it is not, the list and the
	 * page flags disagree, which means a block was handed out twice or put
	 * back while still in use, and every allocation after this one is
	 * suspect.
	 */
	if(unlikely(!has_bit(p->flags,PAGE_FLAG_FREE))){
		report.what="was on a free list without being free";
		report.phys=page_to_phys(p);
		report.order=cur;
		bad=true;
	}else bad=!page_poison_check(p,cur,&report);
	if(unlikely(bad)){
		spinlock_unlock(&page_lock);
		page_report_panic(&report);
	}
	mm_inventory_write_begin();
	list_queue_remove(&free_area[cur],&p->node);
	p->flags&=~PAGE_FLAG_FREE;
	// split the block down, returning each unused upper half to its list
	while(cur>order){
		cur--;
		half=p+(UL(1)<<cur);
		mark_free_block_locked(half,cur);
		page_poison_fill(half,cur);
		list_queue_push(&free_area[cur],&half->node);
	}
	spinlock_lock(&refcount_lock);
	for(size_t i=0;i<(UL(1)<<order);i++){
		p[i].flags=i?0:PAGE_FLAG_HEAD;
		p[i].refcount=i?0:1;
		p[i].order=i?0:order;
		p[i].cache=NULL,p[i].freelist=NULL;
		memzero(p[i].slab_bitmap,sizeof(p[i].slab_bitmap));
		p[i].owner_mm=NULL,p[i].owner_va=0;
		p[i].inuse=0,p[i].objects=0;
		p[i].user_mappings=p[i].user_executable_mappings=0;
		p[i].kernel_executable_mappings=0;
	}
	spinlock_unlock(&refcount_lock);
	free_pages_count-=UL(1)<<order;
	mm_inventory_write_end();
	return p;
}

page*mm_page_compact_finish(uintn_t start_pfn,unsigned order){
	unsigned cur;
	uintn_t block_start,target=start_pfn;
	page*p,*half;
	list*l;
	struct page_fault_report report={0};
	bool bad=false;
	uintn_t flags;
	if(unlikely(order==0||order>=MAX_ORDER))return NULL;
	flags=spinlock_lock_irqsave(&page_lock);
	if(!compact_active||compact_start_pfn!=start_pfn||compact_end_pfn!=start_pfn+(UL(1)<<order))goto fail;
	for(cur=order;cur<MAX_ORDER;cur++)
		for(l=free_area[cur].head;l;l=list_next(l)){
			p=container_of(l,page,node);
			block_start=page_to_pfn(p);
			if(target<block_start||target+(UL(1)<<order)>block_start+(UL(1)<<cur))continue;
			goto found;
		}
	goto fail;
	found:
	if(unlikely(!has_bit(p->flags,PAGE_FLAG_FREE))){
		report.what="was on a free list without being free";
		report.phys=page_to_phys(p);
		report.order=cur;
		bad=true;
	}else bad=!page_poison_check(p,cur,&report);
	if(unlikely(bad)){
		compact_active=false;
		compact_start_pfn=compact_end_pfn=0;
		spinlock_unlock(&page_lock);
		page_report_panic(&report);
	}
	mm_inventory_write_begin();
	list_queue_remove(&free_area[cur],&p->node);
	p->flags&=~PAGE_FLAG_FREE;
	while(cur>order){
		cur--;
		half=p+(UL(1)<<cur);
		if(target>=page_to_pfn(half)){
			mark_free_block_locked(p,cur);
			page_poison_fill(p,cur);
			list_queue_push(&free_area[cur],&p->node);
			p=half;
		}else{
			mark_free_block_locked(half,cur);
			page_poison_fill(half,cur);
			list_queue_push(&free_area[cur],&half->node);
		}
	}
	spinlock_lock(&refcount_lock);
	for(size_t i=0;i<(UL(1)<<order);i++){
		p[i].flags=i?0:PAGE_FLAG_HEAD;
		p[i].refcount=i?0:1;
		p[i].order=i?0:order;
		p[i].cache=NULL,p[i].freelist=NULL;
		memzero(p[i].slab_bitmap,sizeof(p[i].slab_bitmap));
		p[i].owner_mm=NULL,p[i].owner_va=0;
		p[i].inuse=0,p[i].objects=0;
		p[i].user_mappings=p[i].user_executable_mappings=0;
		p[i].kernel_executable_mappings=0;
	}
	spinlock_unlock(&refcount_lock);
	free_pages_count-=UL(1)<<order;
	compact_active=false;
	compact_start_pfn=compact_end_pfn=0;
	mm_inventory_write_end();
	spinlock_unlock_irqrestore(&page_lock,flags);
	return p;
	fail:
	compact_active=false;
	compact_start_pfn=compact_end_pfn=0;
	spinlock_unlock_irqrestore(&page_lock,flags);
	return NULL;
}

static page*alloc_pages_limit_flags(unsigned order,uint32_t flags,uintn_t max_pfn){
	page*p;
	size_t free,target,need;
	struct mm_page_watermarks wm;
	uintn_t irq_flags;
	if(unlikely(order>=MAX_ORDER||max_pfn<UL(1)<<order))EPRET(EINVAL);
	need=UL(1)<<order;
	/* Above low, allocation is the one-lock fast path. */
	irq_flags=spinlock_lock_irqsave(&page_lock);
	p=alloc_pages_locked(order,MM_WMARK_LOW,flags,max_pfn);
	spinlock_unlock_irqrestore(&page_lock,irq_flags);
	if(likely(p))return p;
	if(MM_ALLOC_RECLAIM_RETRIES&&has_bit(flags,MM_ALLOC_RECLAIM)){
		mm_page_watermarks_get(&wm);
		free=mm_page_free_count();
		target=free<wm.high+need?wm.high+need-free:need;
		mm_direct_reclaim(target,flags);
	}
	/* Reclaim was attempted once; preserve only the hard minimum now. */
	irq_flags=spinlock_lock_irqsave(&page_lock);
	p=alloc_pages_locked(order,MM_WMARK_MIN,flags,max_pfn);
	spinlock_unlock_irqrestore(&page_lock,irq_flags);
	if(likely(p))return p;
	if(order>0&&max_pfn==UINTN_MAX&&has_bit(flags,MM_ALLOC_RECLAIM)){
		p=mm_compact_alloc(order,flags);
		if(p)return p;
	}
	/* Only memory pressure warrants a victim; fragmentation does not. */
	free=mm_page_free_count();
	mm_page_watermarks_get(&wm);
	if(MM_ALLOC_OOM_RETRIES&&has_bit(flags,MM_ALLOC_OOM)&&
		(free<need||(!has_bit(flags,MM_ALLOC_RESERVE)&&free-need<wm.low))){
		if(!oom_handle_allocation(order,flags))goto no_oom_retry;
		irq_flags=spinlock_lock_irqsave(&page_lock);
		p=alloc_pages_locked(order,MM_WMARK_MIN,flags,max_pfn);
		spinlock_unlock_irqrestore(&page_lock,irq_flags);
		if(likely(p))return p;
	}
	no_oom_retry:
	/* Non-blocking callers commonly use failure as flow control under a lock. */
	if(unlikely(!(flags&(MM_ALLOC_RECLAIM|MM_ALLOC_OOM)))){
		errno=ENOMEM;
		return NULL;
	}
	EPRET(ENOMEM);
}

page*alloc_pages_flags(unsigned order,uint32_t flags){
	return alloc_pages_limit_flags(order,flags,UINTN_MAX);
}

page*alloc_pages_below(unsigned order,uintn_t max_phys){
	uintn_t max_pfn=max_phys==UINTN_MAX?UINTN_MAX:(max_phys+1U)>>PAGE_SIZE_BITS;
	return alloc_pages_limit_flags(order,MM_ALLOC_DEFAULT,max_pfn);
}

page*alloc_pages(unsigned order){
	return alloc_pages_flags(order,MM_ALLOC_DEFAULT);
}

void free_pages(page*p,unsigned order){
	bool bad=false;
	uintn_t flags;
	if(unlikely(!p))return;
	if(WARN_ON(order>=MAX_ORDER))return;
	if(unlikely(!mem_map))return;
	if(unlikely(pfn_to_page(page_to_pfn(p))!=p)){
		WARN_ON(true);
		return;
	}
	flags=spinlock_lock_irqsave(&page_lock);
	if((p->flags&(PAGE_FLAG_FREE|PAGE_FLAG_RANGE))||!has_bit(p->flags,PAGE_FLAG_HEAD)||p->order!=order)bad=true;
	else{
		if(p->flags&PAGE_FLAG_UNCACHED)cache_inv_data(page_to_virt(p),PAGE_SIZE<<order);
		mm_inventory_write_begin();
		p->flags&=~(PAGE_FLAG_HEAD|PAGE_FLAG_SLAB);
		mm_page_free_block_locked(p,order);
		free_pages_count+=UL(1)<<order;
		mm_inventory_write_end();
	}
	spinlock_unlock_irqrestore(&page_lock,flags);
	if(bad)WARN_ON(true);
}

void mm_page_dump(void){
	char buff[64];
	unsigned order;
	size_t total=0,n;
	int cnt[MAX_ORDER];
	uintn_t flags;
	/*
	 * Snapshot under the lock and log afterwards. Logging allocates, and
	 * an allocation takes page_lock, so logging while holding it
	 * deadlocks the cpu against itself.
	 */
	flags=spinlock_lock_irqsave(&page_lock);
	for(order=0;order<MAX_ORDER;order++)
		cnt[order]=(int)free_area[order].count;
	spinlock_unlock_irqrestore(&page_lock,flags);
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
