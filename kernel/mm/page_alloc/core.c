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
#include<platform.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/cmdline.h>
#include<kernel/mm/memory.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/page.h>
#include<kernel/mm/numa.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<kernel/mm/oom.h>
#include<kernel/task/cgroup.h>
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
static uint64_t page_pressure_generation;
/* Observation wrap is not reachable during any practical system lifetime. */
static uint64_t page_pressure_observation;
static uint64_t min_free_pages=0;
#ifdef CONFIG_FULL_SELFTEST
typedef struct mm_page_counts_test_hook{
	mm_page_counts_test_hook_fn fn;
	void*data;
	task*owner;
	unsigned int in_flight;
}mm_page_counts_test_hook;

static mm_page_counts_test_hook mm_page_counts_test_hook_slot;
static mm_page_counts_test_hook*mm_page_counts_test_hook_active;

void mm_page_counts_set_test_hook(mm_page_counts_test_hook_fn hook,void*data){
	uintn_t flags;
	if(hook){
		while(__atomic_load_n(&mm_page_counts_test_hook_slot.in_flight,
				__ATOMIC_ACQUIRE))cpu_relax();
		flags=spinlock_lock_irqsave(&page_lock);
		mm_page_counts_test_hook_slot.fn=hook;
		mm_page_counts_test_hook_slot.data=data;
		mm_page_counts_test_hook_slot.owner=task_current();
		__atomic_store_n(&mm_page_counts_test_hook_slot.in_flight,0,
			__ATOMIC_RELAXED);
		mm_page_counts_test_hook_active=&mm_page_counts_test_hook_slot;
		spinlock_unlock_irqrestore(&page_lock,flags);
		return;
	}
	flags=spinlock_lock_irqsave(&page_lock);
	if(mm_page_counts_test_hook_active==&mm_page_counts_test_hook_slot)
		mm_page_counts_test_hook_active=NULL;
	spinlock_unlock_irqrestore(&page_lock,flags);
	while(__atomic_load_n(&mm_page_counts_test_hook_slot.in_flight,
			__ATOMIC_ACQUIRE))cpu_relax();
}
#endif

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
static bool reclaiming_shrinkers;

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

size_t page_share_run(page*const*pages,size_t count){
	size_t at=0;
	bool refused=false;
	while(at<count&&!refused){
		size_t end=MIN(count,at+PAGE_COUNT_BATCH);
		uintn_t flags=spinlock_lock_irqsave(&refcount_lock);
		for(;at<end;at++){
			page*p=pages[at];
			if(unlikely(!p||p->refcount<=0)){
				refused=true;
				break;
			}
			p->refcount++;
			p->owner_mm=NULL,p->owner_va=0;
		}
		spinlock_unlock_irqrestore(&refcount_lock,flags);
	}
	return at;
}

void page_drop_run(page**pages,size_t count,struct mm_struct*mm,uintn_t va){
	for(size_t at=0;at<count;){
		size_t end=MIN(count,at+PAGE_COUNT_BATCH);
		uintn_t flags=spinlock_lock_irqsave(&refcount_lock);
		for(;at<end;at++){
			page*p=pages[at];
			if(!p)continue;
			if(p->owner_mm==mm&&p->owner_va==va+at*PAGE_SIZE)
				p->owner_mm=NULL,p->owner_va=0;
			if(unlikely(p->refcount<=0)||--p->refcount)pages[at]=NULL;
		}
		spinlock_unlock_irqrestore(&refcount_lock,flags);
	}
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

uint32_t page_user_mapping_count(page*p){
	uint32_t count=0;
	uintn_t flags;
	if(unlikely(!p))return 0;
	flags=spinlock_lock_irqsave(&refcount_lock);
	count=p->user_mappings;
	spinlock_unlock_irqrestore(&refcount_lock,flags);
	return count;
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
#ifdef CONFIG_FULL_SELFTEST
	mm_page_counts_test_hook*hook=NULL;
#endif
	uintn_t flags=spinlock_lock_irqsave(&page_lock);
	n=total_pages_count;
#ifdef CONFIG_FULL_SELFTEST
	mm_page_counts_test_hook*candidate=mm_page_counts_test_hook_active;
	if(candidate&&candidate->fn&&candidate->owner==task_current()){
		__atomic_add_fetch(&candidate->in_flight,1,__ATOMIC_ACQ_REL);
		mm_page_counts_test_hook_active=NULL;
		hook=candidate;
	}
#endif
	spinlock_unlock_irqrestore(&page_lock,flags);
#ifdef CONFIG_FULL_SELFTEST
	if(hook){
		hook->fn(hook->data);
		__atomic_sub_fetch(&hook->in_flight,1,__ATOMIC_RELEASE);
	}
#endif
	return n;
}

void mm_page_counts_get(mm_page_counts*counts){
	uintn_t flags;
	if(!counts)return;
	flags=spinlock_lock_irqsave(&page_lock);
	counts->total=total_pages_count;
	counts->free=free_pages_count;
	spinlock_unlock_irqrestore(&page_lock,flags);
}

void update_watermarks_locked(void){
	size_t min;
	page_pressure_generation++;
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

void mm_page_pressure_snapshot_get(mm_page_pressure_snapshot*out){
	uintn_t flags;
	if(unlikely(!out))return;
	flags=spinlock_lock_irqsave(&page_lock);
	out->observation=++page_pressure_observation;
	out->free_pages=free_pages_count;
	out->watermarks=page_watermarks;
	out->generation=page_pressure_generation;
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

static size_t shrink_registered(size_t target){
	mm_shrinker*snap[MM_SHRINKER_SNAPSHOT_MAX];
	size_t i,n=0,pass,before,after,goal,available;
	list*l;
	if(__atomic_exchange_n(&reclaiming_shrinkers,true,__ATOMIC_ACQUIRE))return 0;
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
	__atomic_store_n(&reclaiming_shrinkers,false,__ATOMIC_RELEASE);
	return after>before?after-before:0;
}

size_t mm_direct_reclaim_nodes(size_t target,uint32_t flags,const nodemask_t*allowed,int preferred){
	task*t=task_current();
	size_t reclaimed=0;
	if(!target||!t||t->memalloc||!sched_can_block())return 0;
	t->memalloc=true;
	mm_zone*local=mm_zone_for_nid(preferred);
	if(local&&nodemask_test(allowed,preferred))
		reclaimed=shrink_node(local,target,false);
	for(unsigned nid=0;nid<mm_zone_count&&reclaimed<target;nid++)
		if((int)nid!=preferred&&nodemask_test(allowed,nid))
			reclaimed+=shrink_node(&mm_zones[nid],target-reclaimed,false);
	if(reclaimed<target&&!(flags&(MM_ALLOC_NOFS|MM_ALLOC_NOIO)))
		reclaimed+=shrink_registered(target-reclaimed);
	t->memalloc=false;
	return reclaimed;
}

size_t mm_direct_reclaim(size_t target,uint32_t alloc_flags){
	nodemask_t allowed,mems;
	numa_memory_mask(&allowed);
	if(!cgroup_task_mems_allowed(task_current(),&mems))nodemask_and(&allowed,&allowed,&mems);
	return mm_direct_reclaim_nodes(target,alloc_flags,&allowed,NUMA_NO_NODE);
}

/*
 * Build the frame array. The range it has to cover is the union of every
 * MEM_AVAILABLE entry; anything outside that is firmware, mmio or the kernel
 * image and never reaches this allocator.
 */
void mm_page_init(void){
	size_t bytes;
	uintn_t dense_bytes;
	int r;
	if(unlikely(mem_map))return;
	PANIC_IF(r=mm_page_boot_init(),"Cannot build page metadata: %s",strerror(r));
	bytes=mm_page_boot_metadata_bytes();
	dense_bytes=(mem_map_end_pfn-mem_map_start_pfn)*sizeof(page);
	mm_zone_count=(unsigned)numa_max_node()+1U;
	if(!mm_zone_count)mm_zone_count=1;
	mm_zones=zalloc(mm_zone_count*sizeof(*mm_zones));
	PANIC_IF(!mm_zones,"Cannot allocate %u NUMA zones",mm_zone_count);
	for(unsigned nid=0;nid<mm_zone_count;nid++){
		mm_zones[nid].nid=(int)nid;
		mm_zones[nid].start_pfn=UINTN_MAX;
		mm_zones[nid].end_pfn=0;
		spinlock_init(&mm_zones[nid].lock);
		spinlock_init(&mm_zones[nid].file_lru.lock);
	}
	log_debug(
		"page metadata covers pfn 0x%"FMT_HN" - 0x%"FMT_HN" (%"FMT_S" bytes, saved %"FMT_HN" bytes, %u zones)",
		mem_map_start_pfn,mem_map_end_pfn,bytes,dense_bytes-bytes,mm_zone_count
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

static bool page_poison_enabled=false;

bool page_poison_is_enabled(void){
	return page_poison_enabled;
}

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
	memset(page_to_virt(p),PAGE_POISON,len);
}

bool page_poison_check(page*p,unsigned order,struct page_fault_report*r){
	size_t i,len=(size_t)PAGE_SIZE<<order;
	const unsigned char*v;
	if(likely(!page_poison_enabled))return true;
	v=page_to_virt(p);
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

#ifdef CONFIG_MM_SELFTEST
static uintn_t test_withheld_start_pfn,test_withheld_end_pfn;

void mm_page_test_withhold(uintn_t start_pfn,uintn_t end_pfn){
	uintn_t flags=spinlock_lock_irqsave(&page_lock);
	test_withheld_start_pfn=start_pfn,test_withheld_end_pfn=end_pfn;
	spinlock_unlock_irqrestore(&page_lock,flags);
}
#endif

bool block_overlaps_compaction(page*p,unsigned order){
	uintn_t start,end;
#ifdef CONFIG_MM_SELFTEST
	/* fixture pages with no memory behind them are free but never handed out */
	if(unlikely(test_withheld_end_pfn)){
		start=page_to_pfn(p),end=start+(UL(1)<<order);
		if(start<test_withheld_end_pfn&&end>test_withheld_start_pfn)return true;
	}
#endif
	if(!compact_active)return false;
	start=page_to_pfn(p),end=start+(UL(1)<<order);
	return start<compact_end_pfn&&end>compact_start_pfn;
}

bool page_is_free_locked(page*p){
	return (p->flags&(PAGE_FLAG_FREE|PAGE_FLAG_FREE_TAIL))!=0;
}

typedef enum compact_range_state{
	COMPACT_RANGE_READY,
	COMPACT_RANGE_BUSY,
	COMPACT_RANGE_FIXED,
}compact_range_state;

static compact_range_state compact_range_state_locked(uintn_t start_pfn,size_t count){
	for(uintn_t i=0;i<count;i++){
		page*p=mm_pfn_to_page_any(start_pfn+i);
		if(!p||!(p->properties&PAGE_PROP_MANAGED))return COMPACT_RANGE_FIXED;
		if(page_is_free_locked(p))continue;
		if(!has_bit(p->flags,PAGE_FLAG_HEAD)||p->order!=0||has_bit(p->flags,PAGE_FLAG_SLAB)||!page_owner_read(p,NULL,NULL))
			return COMPACT_RANGE_BUSY;
	}
	return COMPACT_RANGE_READY;
}

static bool compact_range_owned_locked(uintn_t start_pfn,size_t count){
	return compact_active&&compact_start_pfn==start_pfn&&compact_end_pfn==start_pfn+count;
}

bool mm_page_compact_range_isolate(uintn_t start_pfn,size_t count,uint64_t wait_ms){
	if(!count||count>UINTN_MAX-start_pfn)return false;
	uintn_t flags=spinlock_lock_irqsave(&page_lock);
	if(compact_active){
		spinlock_unlock_irqrestore(&page_lock,flags);
		return false;
	}
	compact_active=true;
	compact_start_pfn=start_pfn;
	compact_end_pfn=start_pfn+count;
	uint64_t deadline=wait_ms&&timer_is_initialized()?timer_read_milliseconds()+wait_ms:0;
	compact_range_state state=compact_range_state_locked(start_pfn,count);
	while(state==COMPACT_RANGE_BUSY&&deadline&&timer_read_milliseconds()<deadline){
		spinlock_unlock_irqrestore(&page_lock,flags);
		task_msleep(1);
		flags=spinlock_lock_irqsave(&page_lock);
		if(!compact_range_owned_locked(start_pfn,count)){
			spinlock_unlock_irqrestore(&page_lock,flags);
			return false;
		}
		state=compact_range_state_locked(start_pfn,count);
	}
	if(state!=COMPACT_RANGE_READY){
		compact_active=false;
		compact_start_pfn=compact_end_pfn=0;
	}
	spinlock_unlock_irqrestore(&page_lock,flags);
	return state==COMPACT_RANGE_READY;
}

bool mm_page_compact_range_candidate(uintn_t start_pfn,size_t count){
	return mm_page_compact_range_isolate(start_pfn,count,0);
}

bool mm_page_compact_candidate(uintn_t start_pfn,unsigned order){
	if(unlikely(order==0||order>=MAX_ORDER))return false;
	uintn_t count=UL(1)<<order;
	if(unlikely(start_pfn&(count-1)))return false;
	if(unlikely(start_pfn<mem_map_start_pfn||start_pfn>mem_map_end_pfn||count>mem_map_end_pfn-start_pfn))return false;
	return mm_page_compact_range_candidate(start_pfn,count);
}
