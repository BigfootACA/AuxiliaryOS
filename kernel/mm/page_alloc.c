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
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/cmdline.h>
#include<kernel/memory.h>
#include<kernel/spinlock.h>
#include<kernel/page.h>
#include<kernel/oom.h>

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
static bool compact_active=false;
static uintn_t compact_start_pfn=0,compact_end_pfn=0;

/*
 * Keep a small minimum reserve for allocator and teardown progress.  The
 * default is derived from managed RAM, while min_free_pages= overrides it for
 * debugging and constrained systems.  Watermarks are updated whenever a new
 * physical range is added because firmware may describe several banks.
 */
static struct mm_page_watermarks page_watermarks={0};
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
#define MM_ALLOC_RECLAIM_RETRIES 1
#define MM_ALLOC_OOM_RETRIES 1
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
static spinlock refcount_lock=spinlock_initiator;

int page_ref_inc(page*p){
	int r;
	if(unlikely(!p))return 0;
	spinlock_lock(&refcount_lock);
	/* A zero count belongs to the allocator and must not be resurrected. */
	if(unlikely(p->refcount<=0))r=0;
	else r=++p->refcount;
	spinlock_unlock(&refcount_lock);
	return r;
}

int page_ref_dec(page*p){
	int r;
	if(unlikely(!p))return -1;
	spinlock_lock(&refcount_lock);
	if(unlikely(p->refcount<=0))r=-1;
	else r=--p->refcount;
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

void page_owner_set(page*p,struct mm_struct*mm,uintn_t va){
	if(unlikely(!p))return;
	spinlock_lock(&refcount_lock);
	p->owner_mm=mm;
	p->owner_va=mm?va:0;
	spinlock_unlock(&refcount_lock);
}

void page_owner_clear(page*p,struct mm_struct*mm,uintn_t va){
	if(unlikely(!p))return;
	spinlock_lock(&refcount_lock);
	if(p->owner_mm==mm&&p->owner_va==va)
		p->owner_mm=NULL,p->owner_va=0;
	spinlock_unlock(&refcount_lock);
}

bool page_owner_read(page*p,struct mm_struct**mm,uintn_t*va){
	bool owned;
	if(unlikely(!p))return false;
	spinlock_lock(&refcount_lock);
	owned=p->refcount==1&&p->owner_mm!=NULL;
	if(mm)*mm=owned?p->owner_mm:NULL;
	if(va)*va=owned?p->owner_va:0;
	spinlock_unlock(&refcount_lock);
	return owned;
}

size_t mm_page_free_count(void){
	size_t n;
	spinlock_lock(&page_lock);
	n=free_pages_count;
	spinlock_unlock(&page_lock);
	return n;
}

size_t mm_page_total_count(void){
	size_t n;
	spinlock_lock(&page_lock);
	n=total_pages_count;
	spinlock_unlock(&page_lock);
	return n;
}

static void update_watermarks_locked(void){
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
}

void mm_page_watermarks_get(struct mm_page_watermarks*out){
	if(unlikely(!out))return;
	spinlock_lock(&page_lock);
	*out=page_watermarks;
	spinlock_unlock(&page_lock);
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
			available=snap[i]->count?snap[i]->count(snap[i]->private):goal;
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
struct page_fault_report{
	const char*what;
	uintn_t phys;
	unsigned order;
	size_t offset;
	unsigned value;
};

static void page_poison_fill(page*p,unsigned order){
	size_t len=(size_t)PAGE_SIZE<<order;
	if(likely(!page_poison_enabled))return;
	memset(page_to_virt(p),PAGE_POISON,MIN(len,PAGE_POISON_LEN));
}

static bool page_poison_check(page*p,unsigned order,struct page_fault_report*r){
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
static noreturn void page_report_panic(const struct page_fault_report*r){
	panic(
		"page at 0x%"FMT_HN" order %u %s "
		"(offset %"FMT_S", value 0x%02x)",
		r->phys,r->order,r->what,r->offset,r->value
	);
}

static bool block_overlaps_compaction(page*p,unsigned order){
	uintn_t start,end;
	if(!compact_active)return false;
	start=page_to_pfn(p),end=start+(UL(1)<<order);
	return start<compact_end_pfn&&end>compact_start_pfn;
}

static bool page_is_free_locked(page*p){
	return (p->flags&(PAGE_FLAG_FREE|PAGE_FLAG_FREE_TAIL))!=0;
}

bool mm_page_compact_candidate(uintn_t start_pfn,unsigned order){
	uintn_t i,count;
	page*p;
	bool ok=true;
	if(unlikely(order==0||order>=MAX_ORDER))return false;
	count=UL(1)<<order;
	if(unlikely(start_pfn&(count-1)))return false;
	if(unlikely(start_pfn<mem_map_start_pfn||
	   start_pfn+count>mem_map_end_pfn))return false;
	spinlock_lock(&page_lock);
	if(compact_active){
		spinlock_unlock(&page_lock);
		return false;
	}
	compact_active=true;
	compact_start_pfn=start_pfn;
	compact_end_pfn=start_pfn+count;
	for(i=0;i<count;i++){
		p=pfn_to_page(start_pfn+i);
		if(page_is_free_locked(p))continue;
		if(!has_bit(p->flags,PAGE_FLAG_HEAD)||p->order!=0||
		   has_bit(p->flags,PAGE_FLAG_SLAB)||!page_owner_read(p,NULL,NULL)){
			ok=false;
			break;
		}
	}
	if(!ok){
		compact_active=false;
		compact_start_pfn=compact_end_pfn=0;
	}
	spinlock_unlock(&page_lock);
	return ok;
}

void mm_page_compact_abort(void){
	spinlock_lock(&page_lock);
	compact_active=false;
	compact_start_pfn=compact_end_pfn=0;
	spinlock_unlock(&page_lock);
}

// Stamp every page in a free block so compaction can classify tails in O(1).
static void mark_free_block_locked(page*p,unsigned order){
	size_t i,count=UL(1)<<order;
	spinlock_lock(&refcount_lock);
	for(i=0;i<count;i++){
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
	}
	spinlock_unlock(&refcount_lock);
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
	mark_free_block_locked(p,order);
	page_poison_fill(p,order);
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
	update_watermarks_locked();
	spinlock_unlock(&page_lock);
	log_verbose(
		"added %"FMT_S" pages at 0x%"FMT_HN" - 0x%"FMT_HN,
		added,base,end
	);
}

static page*alloc_pages_locked(
	unsigned order,enum mm_watermark_level level,uint32_t flags
){
	unsigned cur;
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
	// find the smallest free block that can satisfy the request
	for(cur=order;cur<MAX_ORDER;cur++)
		for(l=free_area[cur].head;l;l=list_next(l)){
			p=container_of(l,page,node);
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
	}
	spinlock_unlock(&refcount_lock);
	free_pages_count-=UL(1)<<order;
	return p;
}

page*mm_page_compact_finish(uintn_t start_pfn,unsigned order){
	unsigned cur;
	uintn_t block_start,target=start_pfn;
	page*p,*half;
	list*l;
	struct page_fault_report report={0};
	bool bad=false;
	if(unlikely(order==0||order>=MAX_ORDER))return NULL;
	spinlock_lock(&page_lock);
	if(!compact_active||compact_start_pfn!=start_pfn||
	   compact_end_pfn!=start_pfn+(UL(1)<<order))goto fail;
	for(cur=order;cur<MAX_ORDER;cur++)
		for(l=free_area[cur].head;l;l=list_next(l)){
			p=container_of(l,page,node);
			block_start=page_to_pfn(p);
			if(target<block_start||
			   target+(UL(1)<<order)>block_start+(UL(1)<<cur))continue;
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
	}
	spinlock_unlock(&refcount_lock);
	free_pages_count-=UL(1)<<order;
	compact_active=false;
	compact_start_pfn=compact_end_pfn=0;
	spinlock_unlock(&page_lock);
	return p;
	fail:
	compact_active=false;
	compact_start_pfn=compact_end_pfn=0;
	spinlock_unlock(&page_lock);
	return NULL;
}

page*alloc_pages_flags(unsigned order,uint32_t flags){
	page*p;
	size_t free,target,need;
	struct mm_page_watermarks wm;
	if(unlikely(order>=MAX_ORDER))EPRET(EINVAL);
	need=UL(1)<<order;
	/* Above low, allocation is the one-lock fast path. */
	spinlock_lock(&page_lock);
	p=alloc_pages_locked(order,MM_WMARK_LOW,flags);
	spinlock_unlock(&page_lock);
	if(likely(p))return p;
	if(MM_ALLOC_RECLAIM_RETRIES&&has_bit(flags,MM_ALLOC_RECLAIM)){
		mm_page_watermarks_get(&wm);
		free=mm_page_free_count();
		target=free<wm.high+need?wm.high+need-free:need;
		mm_direct_reclaim(target,flags);
	}
	/* Reclaim was attempted once; preserve only the hard minimum now. */
	spinlock_lock(&page_lock);
	p=alloc_pages_locked(order,MM_WMARK_MIN,flags);
	spinlock_unlock(&page_lock);
	if(likely(p))return p;
	if(order>0&&has_bit(flags,MM_ALLOC_RECLAIM)&&
	   (p=mm_compact_alloc(order,flags)))return p;
	/* One OOM victim, one bounded release wait, and one final retry. */
	if(MM_ALLOC_OOM_RETRIES&&has_bit(flags,MM_ALLOC_OOM)&&
	   oom_handle_allocation(order,flags)){
		spinlock_lock(&page_lock);
		p=alloc_pages_locked(order,MM_WMARK_MIN,flags);
		spinlock_unlock(&page_lock);
		if(likely(p))return p;
	}
	/* Non-blocking callers commonly use failure as flow control under a lock. */
	if(unlikely(!(flags&(MM_ALLOC_RECLAIM|MM_ALLOC_OOM)))){
		errno=ENOMEM;
		return NULL;
	}
	EPRET(ENOMEM);
}

page*alloc_pages(unsigned order){
	return alloc_pages_flags(order,MM_ALLOC_DEFAULT);
}

void free_pages(page*p,unsigned order){
	uintn_t addr,start,end;
	bool bad=false;
	if(unlikely(!p))return;
	if(WARN_ON(order>=MAX_ORDER))return;
	if(unlikely(!mem_map))return;
	addr=(uintn_t)p,start=(uintn_t)mem_map;
	end=start+(mem_map_end_pfn-mem_map_start_pfn)*sizeof(page);
	if(unlikely(addr<start||addr>=end)){
		WARN_ON(true);
		return;
	}
	spinlock_lock(&page_lock);
	if(has_bit(p->flags,PAGE_FLAG_FREE)||
	   !has_bit(p->flags,PAGE_FLAG_HEAD)||p->order!=order)bad=true;
	else{
		p->flags&=~(PAGE_FLAG_HEAD|PAGE_FLAG_SLAB);
		free_block_locked(p,order);
		free_pages_count+=UL(1)<<order;
	}
	spinlock_unlock(&page_lock);
	if(bad)WARN_ON(true);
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
