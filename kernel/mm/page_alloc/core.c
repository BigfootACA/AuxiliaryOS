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
#include<value.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/cmdline.h>
#include<kernel/mm/memory.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/page.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/oom.h>
#include"page-allocator-private.h"

page*mem_map=NULL;
uintn_t mem_map_start_pfn=0;
uintn_t mem_map_end_pfn=0;

/*
 * Free blocks per zone and order. A list_queue rather than a bare list head: the
 * queue keeps a tail pointer, so putting a block back is O(1) instead of the
 * walk-to-the-end list_obj_add() does. Splitting a high order block returns
 * one block per order, so that walk was paid up to ten times per allocation.
 *
 * FIFO order is kept deliberately. Handing back the most recently freed block
 * would be friendlier to the cache, but it also recycles memory fast enough
 * to turn a latent use-after-free elsewhere into a crash, so that is a change
 * to make on its own once the tree is known clean.
 */
mm_zone*mm_zones;
unsigned mm_zone_count;
size_t free_pages_count=0;
size_t total_pages_count=0;
spinlock page_lock=spinlock_initiator;
bool compact_active=false;
uintn_t compact_start_pfn=0,compact_end_pfn=0;

/*
 * Keep a small minimum reserve for allocator and teardown progress.  The
 * default is derived from managed RAM, while min_free_pages= overrides it for
 * debugging and constrained systems.  Watermarks are updated whenever a new
 * physical range is added because firmware may describe several banks.
 */
struct mm_page_watermarks page_watermarks={0};
static uint64_t min_free_pages=0;

REGISTER_EARLY_CMDLINE(min_free_pages){
	.key="min_free_pages=",
	.type=cmd_cb_unsigned,
	.target.ptr=&min_free_pages,
	.val_len=sizeof(min_free_pages),
	.min.uint64=0,
	.max.uint64=UINT64_MAX,
};

/* Shrinkers are static subsystem objects and may not disappear while active. */
#define MM_SHRINKER_SNAPSHOT_MAX 32
#define MM_RECLAIM_PASSES 2
static list*shrinkers=NULL;
static spinlock shrinker_lock=spinlock_initiator;
static spinlock reclaim_lock=spinlock_initiator;

/*
 * Guards page->refcount only.
 *
 * A copy-on-write page is shared between address spaces that have different
 * mm->locks, so the reference count cannot be protected by either of them. It
 * gets its own lock rather than page_lock, because page_ref_dec() has to be
 * callable while deciding whether to free the page.
 */
spinlock refcount_lock=spinlock_initiator;

int page_ref_inc(page*p){
	int r;
	uintn_t flags;
	if(unlikely(!p))return 0;
	flags=spinlock_lock_irqsave(&refcount_lock);
	/* A zero count belongs to the allocator and must not be resurrected. */
	if(unlikely(p->refcount<=0))r=0;
	else r=++p->refcount;
	spinlock_unlock_irqrestore(&refcount_lock,flags);
	return r;
}

int page_ref_dec(page*p){
	int r;
	uintn_t flags;
	if(unlikely(!p))return -1;
	flags=spinlock_lock_irqsave(&refcount_lock);
	if(unlikely(p->refcount<=0))r=-1;
	else r=--p->refcount;
	spinlock_unlock_irqrestore(&refcount_lock,flags);
	return r;
}

int page_ref_read(page*p){
	int r;
	uintn_t flags;
	if(unlikely(!p))return 0;
	flags=spinlock_lock_irqsave(&refcount_lock);
	r=p->refcount;
	spinlock_unlock_irqrestore(&refcount_lock,flags);
	return r;
}

void page_owner_set(page*p,struct mm_struct*mm,uintn_t va){
	uintn_t flags;
	if(unlikely(!p))return;
	flags=spinlock_lock_irqsave(&refcount_lock);
	p->owner_mm=mm;
	p->owner_va=mm?va:0;
	spinlock_unlock_irqrestore(&refcount_lock,flags);
}

void page_owner_clear(page*p,struct mm_struct*mm,uintn_t va){
	uintn_t flags;
	if(unlikely(!p))return;
	flags=spinlock_lock_irqsave(&refcount_lock);
	if(p->owner_mm==mm&&p->owner_va==va)
		p->owner_mm=NULL,p->owner_va=0;
	spinlock_unlock_irqrestore(&refcount_lock,flags);
}

bool page_owner_read(page*p,struct mm_struct**mm,uintn_t*va){
	bool owned;
	uintn_t flags;
	if(unlikely(!p))return false;
	flags=spinlock_lock_irqsave(&refcount_lock);
	owned=p->refcount==1&&p->owner_mm!=NULL;
	if(mm)*mm=owned?p->owner_mm:NULL;
	if(va)*va=owned?p->owner_va:0;
	spinlock_unlock_irqrestore(&refcount_lock,flags);
	return owned;
}

bool page_owner_peek(page*p,struct mm_struct**mm,uintn_t*va){
	bool owned;
	uintn_t flags;
	if(unlikely(!p))return false;
	flags=spinlock_lock_irqsave(&refcount_lock);
	owned=p->owner_mm!=NULL;
	if(mm)*mm=owned?p->owner_mm:NULL;
	if(va)*va=owned?p->owner_va:0;
	spinlock_unlock_irqrestore(&refcount_lock,flags);
	return owned;
}

size_t mm_page_free_count(void){
	size_t n;
	uintn_t flags=spinlock_lock_irqsave(&page_lock);
	n=free_pages_count;
	spinlock_unlock_irqrestore(&page_lock,flags);
	return n;
}

size_t mm_page_total_count(void){
	size_t n;
	uintn_t flags=spinlock_lock_irqsave(&page_lock);
	n=total_pages_count;
	spinlock_unlock_irqrestore(&page_lock,flags);
	return n;
}

void update_watermarks_locked(void){
	size_t min;
	if(unlikely(total_pages_count==0)){
		memzero(&page_watermarks,sizeof(page_watermarks));
		return;
	}
	if(min_free_pages)min=(size_t)MIN(min_free_pages,(uint64_t)SIZE_MAX);
	else min=MAX((size_t)16,total_pages_count/256);
	/* Never reserve more than one quarter of a very small machine. */
	min=MIN(min,MAX((size_t)1,total_pages_count/4));
	page_watermarks.min=min;
	page_watermarks.low=MIN(total_pages_count,min+MAX((size_t)1,min/2));
	page_watermarks.high=MIN(total_pages_count,min+MAX((size_t)2,min));
	for(unsigned nid=0;nid<mm_zone_count;nid++){
		mm_zone*zone=&mm_zones[nid];
		if(!zone->managed_pages){
			memzero(&zone->watermarks,sizeof(zone->watermarks));
			continue;
		}
		if(min_free_pages)min=(size_t)MIN(min_free_pages,(uint64_t)SIZE_MAX);
		else min=MAX((size_t)16,zone->managed_pages/256);
		min=MIN(min,MAX((size_t)1,zone->managed_pages/4));
		zone->watermarks.min=min;
		zone->watermarks.low=MIN(zone->managed_pages,min+MAX((size_t)1,min/2));
		zone->watermarks.high=MIN(zone->managed_pages,min+MAX((size_t)2,min));
	}
}

void mm_page_watermarks_get(struct mm_page_watermarks*out){
	uintn_t flags;
	if(unlikely(!out))return;
	flags=spinlock_lock_irqsave(&page_lock);
	*out=page_watermarks;
	spinlock_unlock_irqrestore(&page_lock,flags);
}

bool mm_page_watermark_ok(
	size_t free,unsigned order,enum mm_watermark_level level,uint32_t flags
){
	size_t need,mark;
	struct mm_page_watermarks wm;
	if(unlikely(order>=MAX_ORDER))return false;
	need=UL(1)<<order;
	if(has_bit(flags,MM_ALLOC_RESERVE))return free>=need;
	mm_page_watermarks_get(&wm);
	switch(level){
		case MM_WMARK_MIN:mark=wm.min;break;
		case MM_WMARK_LOW:mark=wm.low;break;
		case MM_WMARK_HIGH:mark=wm.high;break;
		default:return false;
	}
	return free>=need&&free-need>=mark;
}

int mm_shrinker_register(mm_shrinker*s){
	list*l;
	if(unlikely(!s||!s->name||!s->name[0]||!s->scan))RET(EINVAL);
	spinlock_lock(&shrinker_lock);
	if(unlikely(s->registered)){
		spinlock_unlock(&shrinker_lock);
		RET(EALREADY);
	}
	if((l=list_first(shrinkers)))do{
		container_val(cur,l,mm_shrinker,node);
		if(cur==s){
			spinlock_unlock(&shrinker_lock);
			RET(EALREADY);
		}
	}while((l=list_next(l)));
	s->node.prev=s->node.next=NULL;
	list_obj_add(&shrinkers,&s->node);
	s->registered=true;
	spinlock_unlock(&shrinker_lock);
	return 0;
}

void mm_shrinker_unregister(mm_shrinker*s){
	if(unlikely(!s))return;
	spinlock_lock(&shrinker_lock);
	if(s->registered){
		list_obj_strip(&shrinkers,&s->node);
		s->registered=false;
	}
	spinlock_unlock(&shrinker_lock);
}

size_t mm_direct_reclaim(size_t target,uint32_t alloc_flags){
	mm_shrinker*snap[MM_SHRINKER_SNAPSHOT_MAX];
	size_t i,n=0,pass,before,after,goal,available;
	list*l;
	(void)alloc_flags;
	if(unlikely(target==0))return 0;
	/* A shrinker allocation may fail, but it must not recursively reclaim. */
	if(spinlock_trylock(&reclaim_lock)!=0)return 0;
	spinlock_lock(&shrinker_lock);
	if((l=list_first(shrinkers)))do{
		container_val(s,l,mm_shrinker,node);
		if(s->registered&&n<ARRAYLEN(snap))snap[n++]=s;
	}while((l=list_next(l)));
	spinlock_unlock(&shrinker_lock);
	before=mm_page_free_count();
	for(pass=0;pass<MM_RECLAIM_PASSES;pass++){
		for(i=0;i<n;i++){
			after=mm_page_free_count();
			if(after>=before&&after-before>=target)goto done;
			goal=target-(after>=before?after-before:0);
			if(snap[i]->count)available=snap[i]->count(snap[i]->private);
			else available=goal;
			if(!available)continue;
			snap[i]->scan(snap[i]->private,MIN(goal,available));
		}
	}
	done:
	after=mm_page_free_count();
	spinlock_unlock(&reclaim_lock);
	return after>before?after-before:0;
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
	for(uintn_t pfn=mem_map_start_pfn;pfn<mem_map_end_pfn;pfn++){
		page*p=&mem_map[pfn-mem_map_start_pfn];
		p->pfn=pfn;
		p->nid=MM_PAGE_NID_NONE;
		p->zone=MM_PAGE_ZONE_NONE;
	}
	mm_zone_count=(unsigned)numa_max_node()+1U;
	if(!mm_zone_count)mm_zone_count=1;
	mm_zones=zalloc(mm_zone_count*sizeof(*mm_zones));
	PANIC_IF(!mm_zones,"Cannot allocate %u NUMA zones",mm_zone_count);
	for(unsigned nid=0;nid<mm_zone_count;nid++){
		mm_zones[nid].nid=(int)nid;
		mm_zones[nid].start_pfn=UINTN_MAX;
		mm_zones[nid].end_pfn=0;
		spinlock_init(&mm_zones[nid].lock);
	}
	log_info(
		"mem_map covers pfn 0x%"FMT_HN" - 0x%"FMT_HN" (%"FMT_S" bytes, %u zones)",
		mem_map_start_pfn,mem_map_end_pfn,bytes,mm_zone_count
	);
}

// is this block's buddy free and of the same order? page_lock must be held
page*find_buddy(page*p,unsigned order){
	page*b;
	uintn_t pfn=page_to_pfn(p),bpfn=pfn^(UL(1)<<order);
	if(unlikely(!(b=mm_pfn_to_page_any(bpfn))))return NULL;
	/* Buddy blocks may only merge inside one contiguous descriptor extent. */
	if(unlikely(p->section_id!=b->section_id))return NULL;
	if(unlikely(p->nid!=b->nid||p->zone!=b->zone))return NULL;
	// a page that was never handed to us has no PAGE_FLAG_FREE, so it stays put
	if(!has_bit(b->flags,PAGE_FLAG_FREE))return NULL;
	if(b->order!=order)return NULL;
	return b;
}

/*
 * Debug poisoning, off unless page_poison is on the kernel command line.
 *
 * Every block is filled with a recognisable pattern as it is freed and
 * checked for that pattern as it is handed out again. A page that was
 * written to after it was freed, or that was handed out twice, is caught at
 * the moment it is reused rather than crashing something unrelated much
 * later.
 */
#define PAGE_POISON 0x6B

/*
 * Only the first slice of a block is stamped. Filling and checking whole
 * blocks means touching every byte of memory twice per allocation, which at
 * boot is the entire machine and takes minutes under emulation. The head is
 * where a stale pointer or a memset lands first, so it catches what matters
 * for a fraction of the cost.
 */
#define PAGE_POISON_LEN 256

static bool page_poison_enabled=false;

REGISTER_EARLY_CMDLINE(page_poison){
	.key="page_poison",
	.type=cmd_cb_bool,
	.target.ptr=&page_poison_enabled,
	.val_len=sizeof(page_poison_enabled),
};

/*
 * The checks below run with page_lock held, and panic() logs, and logging
 * allocates, and allocating takes page_lock. So a check that fails cannot
 * report it on the spot: it records what it found and the caller releases
 * the lock before saying anything.
 */
void page_poison_fill(page*p,unsigned order){
	size_t len=(size_t)PAGE_SIZE<<order;
	if(likely(!page_poison_enabled))return;
	memset(page_to_virt(p),PAGE_POISON,MIN(len,PAGE_POISON_LEN));
}

bool page_poison_check(page*p,unsigned order,struct page_fault_report*r){
	size_t i,len=(size_t)PAGE_SIZE<<order;
	const unsigned char*v;
	if(likely(!page_poison_enabled))return true;
	v=page_to_virt(p);
	len=MIN(len,PAGE_POISON_LEN);
	for(i=0;i<len;i++){
		if(likely(v[i]==PAGE_POISON))continue;
		r->what="written while it was free";
		r->phys=page_to_phys(p);
		r->order=order;
		r->offset=i;
		r->value=v[i];
		return false;
	}
	return true;
}

// report a failed allocator invariant, called with no lock held
noreturn void page_report_panic(const struct page_fault_report*r){
	panic(
		"page at 0x%"FMT_HN" order %u %s "
		"(offset %"FMT_S", value 0x%02x)",
		r->phys,r->order,r->what,r->offset,r->value
	);
}

bool block_overlaps_compaction(page*p,unsigned order){
	uintn_t start,end;
	if(!compact_active)return false;
	start=page_to_pfn(p),end=start+(UL(1)<<order);
	return start<compact_end_pfn&&end>compact_start_pfn;
}

bool page_is_free_locked(page*p){
	return (p->flags&(PAGE_FLAG_FREE|PAGE_FLAG_FREE_TAIL))!=0;
}

bool mm_page_compact_range_candidate(uintn_t start_pfn,size_t count){
	uintn_t i;
	page*p;
	bool ok=true;
	if(!count||count>UINTN_MAX-start_pfn)return false;
	uintn_t flags=spinlock_lock_irqsave(&page_lock);
	if(compact_active){
		spinlock_unlock_irqrestore(&page_lock,flags);
		return false;
	}
	compact_active=true;
	compact_start_pfn=start_pfn;
	compact_end_pfn=start_pfn+count;
	for(i=0;i<count;i++){
		p=mm_pfn_to_page_any(start_pfn+i);
		if(!p||!(p->properties&PAGE_PROP_MANAGED)){
			ok=false;
			break;
		}
		if(page_is_free_locked(p))continue;
		if(!has_bit(p->flags,PAGE_FLAG_HEAD)||p->order!=0||has_bit(p->flags,PAGE_FLAG_SLAB)||!page_owner_read(p,NULL,NULL)){
			ok=false;
			break;
		}
	}
	if(!ok){
		compact_active=false;
		compact_start_pfn=compact_end_pfn=0;
	}
	spinlock_unlock_irqrestore(&page_lock,flags);
	return ok;
}

bool mm_page_compact_candidate(uintn_t start_pfn,unsigned order){
	if(unlikely(order==0||order>=MAX_ORDER))return false;
	uintn_t count=UL(1)<<order;
	if(unlikely(start_pfn&(count-1)))return false;
	if(unlikely(start_pfn<mem_map_start_pfn||start_pfn>mem_map_end_pfn||count>mem_map_end_pfn-start_pfn))return false;
	return mm_page_compact_range_candidate(start_pfn,count);
}
