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
#include<kernel/mm/numa.h>
#include<kernel/mm/oom.h>
#include<kernel/mm/lmk.h>
#include<kernel/mm/cache.h>
#include<kernel/task/cgroup.h>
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
	bool uncached=p->flags&PAGE_FLAG_UNCACHED;
	mm_inventory_write_begin();
	spinlock_lock(&refcount_lock);
	for(i=0;i<count;i++){
		p[i].properties|=PAGE_PROP_MANAGED;
		p[i].flags=(i?PAGE_FLAG_FREE_TAIL:PAGE_FLAG_FREE)|
			(uncached?PAGE_FLAG_UNCACHED:0);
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
	mm_zone*zone=mm_zone_for_page(p);
	if(unlikely(!zone))return;
	while(order<MAX_ORDER-1){
		if(!(b=find_buddy(p,order)))break;
		// take the buddy off its list and coalesce
		spinlock_lock(&zone->lock);
		list_queue_remove(&zone->free_area[order],&b->node);
		spinlock_unlock(&zone->lock);
		b->flags&=~PAGE_FLAG_FREE;
		pfn=page_to_pfn(p),bpfn=page_to_pfn(b);
		// the merged block starts at whichever half comes first
		if(bpfn<pfn)p=b;
		order++;
	}
	mark_free_block_locked(p,order);
	page_poison_fill(p,order);
	spinlock_lock(&zone->lock);
	list_queue_push(&zone->free_area[order],&p->node);
	spinlock_unlock(&zone->lock);
}

void mm_page_add_range(uintn_t phys,size_t len){
	uintn_t base,end,end_pfn,pfn,span_end;
	unsigned order;
	size_t added=0,span,before,after;
	page*p;
	mm_zone*zone;
	int nid;
	uintn_t flags;
	base=round_up(phys,PAGE_SIZE);
	end=round_down(phys+len,PAGE_SIZE);
	if(unlikely(base>=end))return;
	if(unlikely(!mem_map))return;
	flags=spinlock_lock_irqsave(&page_lock);
	before=free_pages_count;
	end_pfn=end>>PAGE_SIZE_BITS;
	for(pfn=base>>PAGE_SIZE_BITS;pfn<end_pfn;){
		span=mm_pfn_to_page_span_any(pfn,end_pfn-pfn,&p);
		if(unlikely(!span))break;
		if(unlikely(!p)){
			pfn+=span;
			continue;
		}
		span_end=pfn+span;
		nid=numa_node_for_phys(pfn<<PAGE_SIZE_BITS);
		if(nid<0||(unsigned)nid>=mm_zone_count)nid=0;
		zone=&mm_zones[nid];
		/*
		 * Give back the largest block that is both aligned at this pfn
		 * and still inside the range, so the free lists start out with
		 * big contiguous runs instead of a pile of order 0 pages.
		 */
		order=0;
		while(
			order+1<MAX_ORDER&&
			(pfn&((UL(1)<<(order+1))-1))==0&&
			pfn+(UL(1)<<(order+1))<=span_end
		){
			int block_nid=numa_node_for_range(
				pfn<<PAGE_SIZE_BITS,
				(pfn+(UL(1)<<(order+1)))<<PAGE_SIZE_BITS
			);
			if(block_nid<0||(unsigned)block_nid>=mm_zone_count)block_nid=0;
			if(block_nid!=nid)break;
			order++;
		}
		for(size_t index=0;index<(UL(1)<<order);index++){
			p[index].nid=(uint16_t)nid;
			p[index].zone=0;
		}
		mm_page_free_block_locked(p,order);
		free_pages_count+=UL(1)<<order;
		total_pages_count+=UL(1)<<order;
		zone->free_pages+=UL(1)<<order;
		zone->managed_pages+=UL(1)<<order;
		if(pfn<zone->start_pfn)zone->start_pfn=pfn;
		if(pfn+(UL(1)<<order)>zone->end_pfn)
			zone->end_pfn=pfn+(UL(1)<<order);
		added+=UL(1)<<order;
		pfn+=UL(1)<<order;
	}
	update_watermarks_locked();
	after=free_pages_count;
	spinlock_unlock_irqrestore(&page_lock,flags);
	if(added)mm_lmk_post_free(before,after);
	log_verbose(
		"added %"FMT_S" pages at 0x%"FMT_HN" - 0x%"FMT_HN,
		added,base,end
	);
}

static unsigned alloc_node_distance(const mm_alloc_request_t*request,unsigned nid){
	return request->preferred_nid==NUMA_NO_NODE?NUMA_DIST_REMOTE:
		numa_distance(request->preferred_nid,(int)nid);
}

static unsigned alloc_node_order(const mm_alloc_request_t*request,int*node_order){
	unsigned count=0;
	for(unsigned nid=0;nid<mm_zone_count;nid++){
		if(!nodemask_test(&request->allowed,nid)||!mm_zones[nid].managed_pages)continue;
		unsigned distance=alloc_node_distance(request,nid);
		unsigned at=count++;
		while(at&&(
			alloc_node_distance(request,node_order[at-1])>distance||
			(alloc_node_distance(request,node_order[at-1])==distance&&
			(unsigned)node_order[at-1]>nid)
		)){
			node_order[at]=node_order[at-1];
			at--;
		}
		node_order[at]=(int)nid;
	}
	return count;
}

static page*alloc_pages_locked(const mm_alloc_request_t*request,nodemask_t*wake){
	int node_order[NUMA_MAX_NODES];
	unsigned nodes=alloc_node_order(request,node_order);
	unsigned cur,pass,passes=has_bit(request->flags,MM_ALLOC_MOVABLE)?2U:1U;
	/*
	 * The hotplug pass walks every free block to find none when no range
	 * online keeps hotplug pages: ranges onlined in parts (a kexec's free
	 * RAM) serve every allocation and are not looked for there.
	 */
	unsigned first=passes==2U&&!mm_page_hotplug_movable_online()?1U:0U;
	page*p,*half;
	list*l;
	mm_zone*zone;
	struct page_fault_report report={0};
	bool bad=false;
	size_t need=UL(1)<<request->order,mark;
	for(unsigned node=0;node<nodes;node++){
		zone=&mm_zones[node_order[node]];
		if(!has_bit(request->flags,MM_ALLOC_RESERVE)){
			switch(request->level){
				case MM_WMARK_MIN:mark=zone->watermarks.min;break;
				case MM_WMARK_LOW:mark=zone->watermarks.low;break;
				case MM_WMARK_HIGH:mark=zone->watermarks.high;break;
				default:return NULL;
			}
			if(zone->free_pages<need||zone->free_pages-need<mark){
				if(wake)nodemask_set(wake,zone->nid);
				continue;
			}
		}else if(zone->free_pages<need)continue;
		/* Movable users prefer hotplug memory. Kernel allocations never use it. */
		for(pass=first;pass<passes;pass++)
			for(cur=request->order;cur<MAX_ORDER;cur++)
				for(l=zone->free_area[cur].head;l;l=list_next(l)){
					bool hotplug;
					p=container_of(l,page,node);
					hotplug=has_bit(p->properties,PAGE_PROP_HOTPLUG);
					if(has_bit(request->flags,MM_ALLOC_MOVABLE)){
						if((pass==0&&!hotplug)||(pass==1&&hotplug))continue;
					}else if(hotplug)continue;
					if(page_to_pfn(p)>request->max_pfn-need)continue;
					if(block_overlaps_compaction(p,cur))continue;
					goto found;
				}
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
	spinlock_lock(&zone->lock);
	list_queue_remove(&zone->free_area[cur],&p->node);
	spinlock_unlock(&zone->lock);
	p->flags&=~PAGE_FLAG_FREE;
	// split the block down, returning each unused upper half to its list
	while(cur>request->order){
		cur--;
		half=p+(UL(1)<<cur);
		mark_free_block_locked(half,cur);
		page_poison_fill(half,cur);
		spinlock_lock(&zone->lock);
		list_queue_push(&zone->free_area[cur],&half->node);
		spinlock_unlock(&zone->lock);
	}
	spinlock_lock(&refcount_lock);
	for(size_t i=0;i<(UL(1)<<request->order);i++){
		p[i].flags=i?0:PAGE_FLAG_HEAD;
		p[i].refcount=i?0:1;
		p[i].order=i?0:request->order;
		p[i].cache=NULL,p[i].freelist=NULL;
		memzero(p[i].slab_bitmap,sizeof(p[i].slab_bitmap));
		p[i].owner_mm=NULL,p[i].owner_va=0;
		p[i].inuse=0,p[i].objects=0;
		p[i].user_mappings=p[i].user_executable_mappings=0;
		p[i].kernel_executable_mappings=0;
	}
	spinlock_unlock(&refcount_lock);
	free_pages_count-=UL(1)<<request->order;
	zone->free_pages-=UL(1)<<request->order;
	if(wake&&!has_bit(request->flags,MM_ALLOC_RESERVE)&&zone->free_pages<=zone->watermarks.low)
		nodemask_set(wake,zone->nid);
	mm_inventory_write_end();
	return p;
}

page*mm_page_compact_finish(uintn_t start_pfn,unsigned order){
	unsigned cur;
	uintn_t block_start,target=start_pfn;
	page*p,*half;
	list*l;
	mm_zone*zone=NULL;
	struct page_fault_report report={0};
	bool bad=false;
	uintn_t flags;
	if(unlikely(order==0||order>=MAX_ORDER))return NULL;
	flags=spinlock_lock_irqsave(&page_lock);
	if(!compact_active||compact_start_pfn!=start_pfn||compact_end_pfn!=start_pfn+(UL(1)<<order))goto fail;
	for(unsigned nid=0;nid<mm_zone_count&&!zone;nid++)
		for(cur=order;cur<MAX_ORDER;cur++)
			for(l=mm_zones[nid].free_area[cur].head;l;l=list_next(l)){
				p=container_of(l,page,node);
				block_start=page_to_pfn(p);
				if(target<block_start||target+(UL(1)<<order)>block_start+(UL(1)<<cur))continue;
				zone=&mm_zones[nid];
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
	spinlock_lock(&zone->lock);
	list_queue_remove(&zone->free_area[cur],&p->node);
	spinlock_unlock(&zone->lock);
	p->flags&=~PAGE_FLAG_FREE;
	while(cur>order){
		cur--;
		half=p+(UL(1)<<cur);
		if(target>=page_to_pfn(half)){
			mark_free_block_locked(p,cur);
			page_poison_fill(p,cur);
			spinlock_lock(&zone->lock);
			list_queue_push(&zone->free_area[cur],&p->node);
			spinlock_unlock(&zone->lock);
			p=half;
		}else{
			mark_free_block_locked(half,cur);
			page_poison_fill(half,cur);
			spinlock_lock(&zone->lock);
			list_queue_push(&zone->free_area[cur],&half->node);
			spinlock_unlock(&zone->lock);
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
	zone->free_pages-=UL(1)<<order;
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

static void alloc_request_init(
	mm_alloc_request_t*request,unsigned order,uint32_t flags,uintn_t max_pfn
){
	*request=(mm_alloc_request_t){
		.order=order,.level=MM_WMARK_LOW,.flags=flags,
		.preferred_nid=NUMA_NO_NODE,.max_pfn=max_pfn,
	};
	nodemask_zero(&request->allowed);
	numa_memory_mask(&request->allowed);
	if(nodemask_empty(&request->allowed))nodemask_set(&request->allowed,0);
	request->preferred_nid=numa_cpu_node((unsigned)cpu_get_number());
	request->unrestricted=true;
}

static page*alloc_pages_request(mm_alloc_request_t*request){
	page*p;
	size_t free,target,need;
	struct mm_page_watermarks wm;
	nodemask_t memory,wake={};
	uintn_t irq_flags;
	bool unconstrained,can_reclaim;
	if(unlikely(request->order>=MAX_ORDER||
		request->max_pfn<UL(1)<<request->order))EPRET(EINVAL);
	need=UL(1)<<request->order;
	numa_memory_mask(&memory);
	unconstrained=request->max_pfn==UINTN_MAX&&
		nodemask_equal(&request->allowed,&memory);
	/* Above low, allocation is the one-lock fast path. */
	irq_flags=spinlock_lock_irqsave(&page_lock);
	p=alloc_pages_locked(request,&wake);
	spinlock_unlock_irqrestore(&page_lock,irq_flags);
	/* Movable faults also permit mm->lock to nest outside sched_lock. */
	if(!nodemask_empty(&wake)&&(sched_can_block()||has_bit(request->flags,MM_ALLOC_MOVABLE)))
		for(unsigned nid=0;nid<mm_zone_count;nid++)
			if(nodemask_test(&wake,nid))wakeup_kswapd(&mm_zones[nid]);
	if(likely(p))return p;
	/* Let kswapd work while there is still headroom above min. */
	request->level=MM_WMARK_MIN;
	irq_flags=spinlock_lock_irqsave(&page_lock);
	p=alloc_pages_locked(request,NULL);
	spinlock_unlock_irqrestore(&page_lock,irq_flags);
	if(likely(p))return p;
	can_reclaim=sched_can_block()&&!task_current()->memalloc;
	if(can_reclaim&&(request->flags&(MM_ALLOC_RECLAIM|MM_ALLOC_OOM))){
		mm_page_watermarks_get(&wm);
		free=mm_page_free_count();
		target=free<wm.high+need?wm.high+need-free:need;
		mm_direct_reclaim_nodes(target,request->flags,&request->allowed,request->preferred_nid);
		mm_lmk_post_reclaim(request->order,request->flags,request->unrestricted);
		irq_flags=spinlock_lock_irqsave(&page_lock);
		p=alloc_pages_locked(request,NULL);
		spinlock_unlock_irqrestore(&page_lock,irq_flags);
		if(p)return p;
	}
	/* The existing compactor cannot preserve node and physical constraints. */
	if(can_reclaim&&request->order>0&&unconstrained&&
		has_bit(request->flags,MM_ALLOC_RECLAIM)&&
		!(request->flags&(MM_ALLOC_NORETRY|MM_ALLOC_NOFS|MM_ALLOC_NOIO))){
		p=mm_compact_alloc(request->order,request->flags);
		if(p)return p;
	}
	/* Only memory pressure warrants a victim; fragmentation does not. */
	free=mm_page_free_count();
	mm_page_watermarks_get(&wm);
	if(can_reclaim&&has_bit(request->flags,MM_ALLOC_OOM)&&
		!(request->flags&(MM_ALLOC_NORETRY|MM_ALLOC_NOFS|MM_ALLOC_NOIO))&&
		(free<need||(!has_bit(request->flags,MM_ALLOC_RESERVE)&&free-need<wm.low))){
		if(!oom_handle_allocation(request->order,request->flags))goto no_oom_retry;
		irq_flags=spinlock_lock_irqsave(&page_lock);
		p=alloc_pages_locked(request,NULL);
		spinlock_unlock_irqrestore(&page_lock,irq_flags);
		if(likely(p))return p;
	}
	no_oom_retry:
	/* Non-blocking callers commonly use failure as flow control under a lock. */
	if(unlikely(!(request->flags&(MM_ALLOC_RECLAIM|MM_ALLOC_OOM)))){
		errno=ENOMEM;
		return NULL;
	}
	EPRET(ENOMEM);
}

static page*alloc_pages_limit_flags(unsigned order,uint32_t flags,uintn_t max_pfn){
	mm_alloc_request_t request;
	if(unlikely(order>=MAX_ORDER||max_pfn<UL(1)<<order))EPRET(EINVAL);
	alloc_request_init(&request,order,flags,max_pfn);
	request.unrestricted=max_pfn==UINTN_MAX;
	return alloc_pages_request(&request);
}

page*alloc_pages_node(int nid,unsigned order,uint32_t flags){
	mm_alloc_request_t request;
	if(order>=MAX_ORDER)EPRET(EINVAL);
	if(nid<0||(unsigned)nid>=mm_zone_count)EPRET(EINVAL);
	alloc_request_init(&request,order,flags,UINTN_MAX);
	request.preferred_nid=nid;
	request.unrestricted=false;
	return alloc_pages_request(&request);
}

page*alloc_pages_policy_node(
	int nid,unsigned order,uint32_t flags,const nodemask_t*allowed,bool strict
){
	mm_alloc_request_t request;
	nodemask_t memory;
	if(order>=MAX_ORDER||!allowed)EPRET(EINVAL);
	alloc_request_init(&request,order,flags,UINTN_MAX);
	numa_memory_mask(&memory);
	nodemask_and(&request.allowed,allowed,&memory);
	if(nodemask_empty(&request.allowed))EPRET(ENOMEM);
	if(nid!=NUMA_NO_NODE)request.preferred_nid=nid;
	request.strict=strict;
	request.unrestricted=false;
	return alloc_pages_request(&request);
}

page*alloc_pages_policy(
	unsigned order,uint32_t flags,const nodemask_t*allowed,bool strict
){
	return alloc_pages_policy_node(NUMA_NO_NODE,order,flags,allowed,strict);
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

void page_split(page*p,unsigned order){
	size_t count;
	uint32_t keep;
	uintn_t flags;
	if(unlikely(!p||!order||order>=MAX_ORDER))return;
	count=UL(1)<<order;
	flags=spinlock_lock_irqsave(&page_lock);
	if(WARN_ON((p->flags&(PAGE_FLAG_FREE|PAGE_FLAG_RANGE|PAGE_FLAG_SLAB))||
		!has_bit(p->flags,PAGE_FLAG_HEAD)||p->order!=order)){
		spinlock_unlock_irqrestore(&page_lock,flags);
		return;
	}
	keep=p->flags&PAGE_FLAG_UNCACHED;
	mm_inventory_write_begin();
	spinlock_lock(&refcount_lock);
	for(size_t i=0;i<count;i++){
		p[i].flags=PAGE_FLAG_HEAD|keep;
		p[i].refcount=1;
		p[i].order=0;
	}
	spinlock_unlock(&refcount_lock);
	mm_inventory_write_end();
	spinlock_unlock_irqrestore(&page_lock,flags);
}

void free_pages(page*p,unsigned order){
	bool bad=false;
	size_t before=0,after=0;
	mm_zone*zone;
	uintn_t flags;
	if(unlikely(!p))return;
	if(WARN_ON(order>=MAX_ORDER))return;
	if(unlikely(!mem_map))return;
	if(unlikely(pfn_to_page(page_to_pfn(p))!=p)){
		WARN_ON(true);
		return;
	}
	if(unlikely(!(zone=mm_zone_for_page(p)))){
		WARN_ON(true);
		return;
	}
	/* Uncharging can free its charge record and re-enter the allocator. */
	flags=spinlock_lock_irqsave(&page_lock);
	bad=(p->flags&(PAGE_FLAG_FREE|PAGE_FLAG_RANGE))||
		!has_bit(p->flags,PAGE_FLAG_HEAD)||p->order!=order;
	spinlock_unlock_irqrestore(&page_lock,flags);
	if(!bad)cgroup_memory_uncharge_page(p);
	flags=spinlock_lock_irqsave(&page_lock);
	if((p->flags&(PAGE_FLAG_FREE|PAGE_FLAG_RANGE))||!has_bit(p->flags,PAGE_FLAG_HEAD)||p->order!=order)bad=true;
	else{
		before=free_pages_count;
		if(p->flags&PAGE_FLAG_UNCACHED)cache_inv_data(page_to_virt(p),PAGE_SIZE<<order);
		mm_inventory_write_begin();
		p->flags&=~(PAGE_FLAG_HEAD|PAGE_FLAG_SLAB);
		mm_page_free_block_locked(p,order);
		free_pages_count+=UL(1)<<order;
		after=free_pages_count;
		zone->free_pages+=UL(1)<<order;
		mm_inventory_write_end();
	}
	spinlock_unlock_irqrestore(&page_lock,flags);
	if(!bad)mm_lmk_post_free(before,after);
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
	for(order=0;order<MAX_ORDER;order++){
		cnt[order]=0;
		for(unsigned nid=0;nid<mm_zone_count;nid++)
			cnt[order]+=(int)mm_zones[nid].free_area[order].count;
	}
	spinlock_unlock_irqrestore(&page_lock,flags);
	for(order=0;order<MAX_ORDER;order++){
		if(cnt[order]<=0)continue;
		n=(size_t)cnt[order]*(UL(1)<<order);
		total+=n;
log_debug(
			"order %2u: %5d blocks, %"FMT_S" pages (%s)",
			order,cnt[order],n,readable_float(buff,n*PAGE_SIZE)
		);
	}
log_debug(
		"%"FMT_S" of %"FMT_S" pages free (%s)",
		total,total_pages_count,readable_float(buff,total*PAGE_SIZE)
	);
}

bool mm_physical_managed(uint64_t address,size_t size){
	if(!size||address%PAGE_SIZE||address>UINT64_MAX-size)return false;
	size=round_up(size,PAGE_SIZE);
	if(address>UINT64_MAX-size)return false;
	for(size_t offset=0;offset<size;offset+=PAGE_SIZE){
		page*target=mm_pfn_to_page((address+offset)>>PAGE_SIZE_BITS);
		if(!target||!(target->properties&PAGE_PROP_MANAGED))return false;
	}
	return true;
}
