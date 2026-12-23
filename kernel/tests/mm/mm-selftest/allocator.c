/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Memory management self test
 *
 * Enable with mm_selftest=1 on the kernel command line.
 *
 */

#include "mm-selftest-private.h"
#include<kernel/mm/numa.h>
#include<kernel/mm/page-range.h>
#include<kernel/task/signal.h>
#include "../../../mm/page_alloc/page-allocator-private.h"

size_t passed=0,failed=0;

void check(bool ok,const char*what){
	if(ok){
		passed++;
		log_debug("pass: %s",what);
		return;
	}
	failed++;
	log_error("FAIL: %s",what);
}

void test_alloc(void){
	void*a;
	void *overflow;
	// a zero sized request has no valid answer here, it must be rejected
	check(mm_mem_alloc(0)==NULL,"mm_mem_alloc(0) rejected");
	/*
	 * These used to wrap when the memdesc overhead was added before the
	 * size was validated, which let the trailing magic be written far
	 * outside the block and corrupt the neighbouring tlsf header.
	 */
	check(mm_mem_alloc(SIZE_MAX)==NULL,"mm_mem_alloc(SIZE_MAX) rejected");
	check(mm_mem_alloc(SIZE_MAX-10)==NULL,"mm_mem_alloc(SIZE_MAX-10) rejected");
	check(mm_mem_alloc_align(PAGE_SIZE,SIZE_MAX-10)==NULL,"aligned overflow rejected");
	// round_up() only works for powers of two
	check(mm_mem_alloc_align(24,64)==NULL,"non power of two alignment rejected");
	check(mm_mem_alloc_align(0,64)==NULL,"zero alignment rejected");
	check(!(PAGE_FLAG_PRIVATE_FILE_DIRTY &
		(PAGE_FLAG_RANGE | PAGE_FLAG_MIGRATING)),
		"private file marker does not overlap page ownership flags");
	overflow = calloc(SIZE_MAX, SIZE_MAX);
	check(!overflow, "calloc rejects multiplication overflow");
	if (overflow)
		free(overflow);
	if((a=mm_mem_alloc(64))){
		memset(a,0xAB,64);
		mm_mem_free(a);
		check(true,"alloc/write/free 64 bytes");
	}else check(false,"alloc 64 bytes");
}

void test_align(void){
	void*p;
	size_t align;
	for(align=8;align<=SIZE_64KB;align<<=1){
		if(!(p=mm_mem_alloc_align(align,align*2+7))){
			check(false,"aligned allocation");
			continue;
		}
		// the whole payload must be writable and the block must free cleanly
		memset(p,0x5A,align*2+7);
		check(((uintn_t)p%align)==0,"aligned allocation is aligned");
		mm_mem_free(p);
	}
}

void test_free_null(void){
	// ISO C requires this to be a no-op, cleanup paths rely on it
	mm_mem_free(NULL);
	free(NULL);
	check(true,"free(NULL) is a no-op");
}

void test_realloc(void){
	char*p;
	size_t i;
	bool kept=true;
	if(!(p=mm_mem_alloc(64))){
		check(false,"realloc: initial allocation");
		return;
	}
	for(i=0;i<64;i++)p[i]=(char)(i+1);
	// growing must preserve the old contents
	if(!(p=mm_mem_realloc(p,256))){
		check(false,"realloc: grow");
		return;
	}
	for(i=0;i<64;i++)if(p[i]!=(char)(i+1))kept=false;
	check(kept,"realloc grow keeps contents");
	// shrinking must preserve the surviving prefix
	if(!(p=mm_mem_realloc(p,32))){
		check(false,"realloc: shrink");
		return;
	}
	kept=true;
	for(i=0;i<32;i++)if(p[i]!=(char)(i+1))kept=false;
	check(kept,"realloc shrink keeps prefix");
	check(mm_mem_realloc(p,0)==NULL,"realloc to zero frees");
	p=mm_mem_realloc(NULL,32);
	check(p!=NULL,"realloc(NULL) allocates");
	if(p)mm_mem_free(p);
}

void test_phy_map(void){
	memory_map item;
	bool found;
	// the reserved page at address zero is always present
	found=mm_lookup_phy_map_item(&item,0);
	check(found&&item.type==MEM_RESERVED,"lookup finds the nullptr guard page");
	found=mm_lookup_phy_map_item(&item,PAGE_SIZE-1);
	check(found&&item.type==MEM_RESERVED,"lookup finds the last byte of a range");
	// nothing is mapped at the very top of the physical address space
	check(
		!mm_lookup_phy_map_item(&item,
			(uintn_t)(PHY_ADDR_MAX&~(PAGE_SIZE-1))),
		"lookup misses an unmapped address"
	);
	check(mm_get_phy_map_count()>0,"physical map is not empty");
	check(
		mm_get_phy_type_size(MEM_HEAP)>=MIN_MEMORY,
		"heap type covers at least the minimum memory"
	);
}

void test_usage(void){
	void*a;
	size_t before,after,freed;
	before=mm_get_heap_usage();
	if(!(a=mm_mem_alloc(4096))){
		check(false,"usage: allocation");
		return;
	}
	after=mm_get_heap_usage();
	mm_mem_free(a);
	freed=mm_get_heap_usage();
	// sample all three before logging: the logger allocates too
	check(after>before,"heap usage grows on allocation");
	check(freed==before,"heap usage shrinks back on free");
}

/* Caller holds page_lock, so the lists and counter describe one instant. */
static bool test_free_count_consistent(void)
{
	size_t count = 0;

	for (unsigned int order = 0; order < MAX_ORDER; order++)
		for (unsigned int nid = 0; nid < mm_zone_count; nid++)
			for (struct list *node = mm_zones[nid].free_area[order].head; node; node = list_next(node))
				count += UL(1) << order;
	return count == free_pages_count;
}

static bool test_page_poison_block(page*p,unsigned order,bool isolated){
	if(!isolated)return false;
	if(!page_poison_is_enabled())return true;
	const uint8_t*data=page_to_virt(p);
	for(size_t i=0;i<((size_t)PAGE_SIZE<<order);i++)if(data[i]!=0x6b)return false;
	return true;
}

/* Keep the owned test block unavailable to unrelated allocations after free. */
bool test_block_isolate(page *block, unsigned int order)
{
	uintn_t flags = spinlock_lock_irqsave(&page_lock);
	bool isolated = !compact_active && block->flags == PAGE_FLAG_HEAD &&
			block->order == order && page_ref_read(block) == 1 &&
			test_free_count_consistent();

	if (isolated) {
		compact_start_pfn = page_to_pfn(block);
		compact_end_pfn = compact_start_pfn + (UL(1) << order);
		compact_active = true;
	}
	spinlock_unlock_irqrestore(&page_lock, flags);
	return isolated;
}

bool test_block_returned(page *block, unsigned int order)
{
	uintn_t first = page_to_pfn(block), end = first + (UL(1) << order);
	uintn_t flags = spinlock_lock_irqsave(&page_lock);
	size_t count = 0;
	bool returned = test_free_count_consistent() && compact_active &&
			compact_start_pfn == first &&
			compact_end_pfn == end;

	for (unsigned int current = 0; current < MAX_ORDER; current++) {
		for (unsigned int nid = 0; nid < mm_zone_count; nid++) {
			for (struct list *node = mm_zones[nid].free_area[current].head; node; node = list_next(node)) {
				page *head = container_of(node, page, node);
			uintn_t start = page_to_pfn(head);
			uintn_t last = start + (UL(1) << current);

				if (start < end && last > first)
					count += MIN(last, end) - MAX(start, first);
			}
		}
	}
	for (size_t index = 0; index < (UL(1) << order); index++)
		if (!page_is_free_locked(block + index) || page_ref_read(block + index))
			returned = false;
	returned = returned && count == (UL(1) << order);
	spinlock_unlock_irqrestore(&page_lock, flags);
	return returned;
}

bool test_block_release(page *block, unsigned int order)
{
	uintn_t first = page_to_pfn(block), end = first + (UL(1) << order);
	uintn_t flags = spinlock_lock_irqsave(&page_lock);
	bool owned = compact_active && compact_start_pfn == first &&
		     compact_end_pfn == end;

	if (owned) {
		compact_active = false;
		compact_start_pfn = 0;
		compact_end_pfn = 0;
	}
	spinlock_unlock_irqrestore(&page_lock, flags);
	return owned;
}

void test_pages(void){
	page*p,*q;
	unsigned order;
	bool isolated, released, conserved = true;
	check(!test_page_poison_block((page*)UINTPTR_MAX,0,false),
		"failed isolation skips free-page poison reads");
	// an invalid order must be refused rather than wrapping the free lists
	check(alloc_pages(MAX_ORDER)==NULL,"alloc_pages(MAX_ORDER) rejected");
	if(!(p=alloc_page())){
		check(false,"alloc a single page");
		return;
	}
	isolated = test_block_isolate(p, 0);
	check(isolated, "one page leaves the free pool");
	// every conversion has to round trip, kfree depends on virt_to_page
	check(virt_to_page(page_to_virt(p))==p,"virt_to_page round trips");
	check(phys_to_page(page_to_phys(p))==p,"phys_to_page round trips");
	check(pfn_to_page(page_to_pfn(p))==p,"pfn_to_page round trips");
	check(((uintn_t)page_to_virt(p)%PAGE_SIZE)==0,"a page is page aligned");
	memset(page_to_virt(p),0x5A,PAGE_SIZE);
	free_page(p);
	check(test_page_poison_block(p,0,isolated),"page poison covers the whole page");
	conserved = isolated && test_block_returned(p, 0);
	if (isolated) {
		released = test_block_release(p, 0);
		conserved = conserved && released;
	}
	check(conserved, "the page comes back");
	// a higher order block must be aligned to its own size
	for(order=1;order<6;order++){
		if(!(q=alloc_pages(order))){
			check(false,"alloc a higher order block");
			conserved = false;
			continue;
		}
		isolated = test_block_isolate(q, order);
		check(
			isolated && (page_to_phys(q) % (PAGE_SIZE << order)) == 0,
			"a buddy block is aligned to its order"
		);
		// the whole block has to be writable, not just the first page
		memset(page_to_virt(q),0xA5,PAGE_SIZE<<order);
		free_pages(q,order);
		check(test_page_poison_block(q,order,isolated),"page poison covers the whole block");
		conserved = conserved && isolated && test_block_returned(q, order);
		if (isolated) {
			released = test_block_release(q, order);
			conserved = conserved && released;
		}
	}
	check(conserved, "splitting and merging conserves pages");
}

void test_numa_zones(void){
	size_t free=0,managed=0,global_free,global_managed;
	bool listed=true,identity=true,placed=true,bounds=true,allowed=true;
	int preferred=NUMA_NO_NODE;
	uintn_t flags=spinlock_lock_irqsave(&page_lock);
	for(unsigned nid=0;nid<mm_zone_count;nid++){
		mm_zone*zone=&mm_zones[nid];
		size_t zone_free=0;
		managed+=zone->managed_pages;
		if(zone->managed_pages&&(
			zone->start_pfn>=zone->end_pfn||
			zone->end_pfn>(VIRT_MEMORY_SIZE>>PAGE_SIZE_BITS)
		))bounds=false;
		for(unsigned order=0;order<MAX_ORDER;order++)
			for(list*l=zone->free_area[order].head;l;l=list_next(l)){
				page*head=container_of(l,page,node);
				zone_free+=UL(1)<<order;
				for(size_t index=0;index<(UL(1)<<order);index++){
					page*p=mm_pfn_to_page_any(page_to_pfn(head)+index);
					if(!p||p->nid!=nid||p->zone!=0)identity=false;
				}
			}
		if(zone_free!=zone->free_pages)listed=false;
		free+=zone_free;
	}
	global_free=free_pages_count;
	global_managed=total_pages_count;
	spinlock_unlock_irqrestore(&page_lock,flags);
	check(managed==global_managed,"per-node managed pages sum to the global total");
	check(free==global_free&&listed,"per-node free lists and counters agree globally");
	check(identity,"every free page retains its immutable node and zone identity");
	check(bounds,"every populated zone has a bounded physical PFN range");
	for(unsigned nid=0;nid<mm_zone_count;nid++){
		if(!mm_zones[nid].managed_pages)continue;
		page*p=alloc_pages_node(nid,MIN(2U,MAX_ORDER-1U),MM_ALLOC_RESERVE);
		if(!p||p->nid!=nid)placed=false;
		for(size_t index=0;p&&index<(UL(1)<<MIN(2U,MAX_ORDER-1U));index++)
			if(p[index].nid!=nid)placed=false;
		if(p)free_pages(p,MIN(2U,MAX_ORDER-1U));
	}
	check(placed,"node-local high-order allocation obeys every populated node");
	for(unsigned nid=0;nid<mm_zone_count;nid++)if(mm_zones[nid].managed_pages){
		if(preferred==NUMA_NO_NODE)preferred=(int)nid;
		if((int)nid!=numa_cpu_node((unsigned)cpu_get_number())){
			preferred=(int)nid;
			break;
		}
	}
	if(preferred!=NUMA_NO_NODE){
		nodemask_t allowed_mask;
		int local=numa_cpu_node((unsigned)cpu_get_number());
		nodemask_zero(&allowed_mask);
		nodemask_set(&allowed_mask,(unsigned)preferred);
		page*p=alloc_pages_policy(0,MM_ALLOC_RESERVE,&allowed_mask,true);
		if(!p||p->nid!=(uint16_t)preferred)allowed=false;
		if(p)free_pages(p,0);
		int nearest=numa_nearest_memory_node(local,&allowed_mask);
		if(nearest!=preferred)allowed=false;
	}
	check(allowed,"policy and distance masks cannot escape their allowed node");
	page*block=alloc_pages(2);
	if(block){
		uintn_t maximum=page_to_phys(block)+(PAGE_SIZE<<2)-1;
		free_pages(block,2);
		page*bounded=alloc_pages_below(2,maximum);
		check(bounded&&page_to_phys(bounded)+(PAGE_SIZE<<2)-1<=maximum,
			"the physical ceiling checks the complete high-order block");
		if(bounded)free_pages(bounded,2);
	}else check(false,"allocate a block for the physical ceiling test");
	nodemask_t empty;
	nodemask_zero(&empty);
	check(!alloc_pages_policy(0,MM_ALLOC_RESERVE,&empty,true)&&errno==ENOMEM,
		"an empty policy mask cannot fall back to another node");
}

struct reclaim_test_state{
	page*held;
	task *owner;
	size_t scans;
	size_t released;
	bool nested_suppressed;
};

static size_t reclaim_test_count(void*private){
	struct reclaim_test_state*s=private;
	task *owner = __atomic_load_n(&s->owner, __ATOMIC_ACQUIRE);

	if (!owner || task_current() != owner)
		return 0;
	return s->held?1:0;
}

static size_t reclaim_test_scan(void*private,size_t target){
	struct reclaim_test_state*s=private;
	page*probe;
	task *owner = __atomic_load_n(&s->owner, __ATOMIC_ACQUIRE);

	if (!owner || task_current() != owner)
		return 0;
	s->scans++;
	/* This must return immediately instead of recursing into this callback. */
	s->nested_suppressed=mm_direct_reclaim(1,MM_ALLOC_RECLAIM)==0;
	/* Proves the callback is not running under the buddy lock. */
	probe=alloc_pages_flags(0,MM_ALLOC_RESERVE);
	if(probe)free_page(probe);
	if(!target||!s->held)return 0;
	free_page(s->held);
	s->held=NULL;
	s->released++;
	return 1;
}

void test_reclaim_watermarks(void){
	struct mm_page_watermarks wm;
	static struct reclaim_test_state state;

	static mm_shrinker shrinker = {
		.name="selftest",
		.count=reclaim_test_count,
		.scan=reclaim_test_scan,
		.private=&state,
	};
	page *held;
	bool isolated, released = false;

	__atomic_store_n(&state.owner, NULL, __ATOMIC_RELEASE);
	state.held = NULL;
	state.scans = 0;
	state.released = 0;
	state.nested_suppressed = false;
	__atomic_store_n(&state.owner, task_current(), __ATOMIC_RELEASE);
	mm_page_watermarks_get(&wm);
	check(wm.min>0&&wm.min<wm.low&&wm.low<wm.high,"page watermarks are ordered");
	check(mm_page_watermark_ok(wm.low+1,0,MM_WMARK_LOW,0),"low watermark accepts one allocatable page above it");
	check(!mm_page_watermark_ok(wm.low,0,MM_WMARK_LOW,0),"low watermark preserves its reserve");
	check(mm_page_watermark_ok(1,0,MM_WMARK_HIGH,MM_ALLOC_RESERVE),"reserve allocation bypasses watermarks");
	check(!mm_page_watermark_ok(0,0,MM_WMARK_MIN,MM_ALLOC_RESERVE),"reserve allocation still needs a real page");
	check(mm_shrinker_register(NULL)==EINVAL,"a null shrinker is rejected");
	check(mm_shrinker_register(&shrinker)==0,"a shrinker registers");
	check(mm_shrinker_register(&shrinker)==EALREADY,"a shrinker cannot register twice");
	state.held=alloc_pages_flags(0,MM_ALLOC_RESERVE);
	if(!state.held){
		check(false,"hold a page for reclaim");
		mm_shrinker_unregister(&shrinker);
		__atomic_store_n(&state.owner, NULL, __ATOMIC_RELEASE);
		return;
	}
	held = state.held;
	isolated = test_block_isolate(held, 0);
	/* A whole-pool target visits this shrinker even if earlier ones free pages. */
	(void)mm_direct_reclaim(mm_page_total_count(), MM_ALLOC_RECLAIM);
	check(isolated && state.released == 1 && !state.held &&
	      test_block_returned(held, 0),
	      "direct reclaim returns a page to the buddy allocator");
	check(state.scans==1,"direct reclaim invokes the registered callback");
	check(state.nested_suppressed,"nested direct reclaim is suppressed");
	mm_shrinker_unregister(&shrinker);
	__atomic_store_n(&state.owner, NULL, __ATOMIC_RELEASE);
	if (state.held) {
		free_page(state.held);
		state.held = NULL;
	}
	if (isolated)
		released = test_block_release(held, 0);
	check(!shrinker.registered && (!isolated || released), "a shrinker unregisters");
}

void test_page_table_pages(void){
	mmu_table*table;
	size_t before,allocated,after;
	bool used_buddy=false,returned=false;
	before=mm_page_free_count();
	table=mmu_alloc_tbl();
	allocated=mm_page_free_count();
	if(table){
		used_buddy=before==allocated+1;
		mmu_free_tbl(table);
	}
	after=mm_page_free_count();
	returned=table&&after==before;
	check(table!=NULL,"allocate a runtime page table");
	check(used_buddy,"runtime page tables preserve the emergency pool");
	check(returned,"freeing a page table returns its buddy page");
}

void test_oom_selection(void){
	task*a=NULL,*b=NULL,*c=NULL,*v;
	task*set[3];
	mm_struct*ma=NULL,*mb=NULL,*mc=NULL;
	pid_t saved_pid;
	int adj;
	uint64_t events=oom_event_count(),skipped=0;
	oom_report_limit limit={0};
	check(oom_event_count()==events,"OOM event accounting is stable without an event");
	check(oom_report_due(&limit,0,7,&skipped)&&!skipped,"the first OOM event without a victim is reported");
	check(
		!oom_report_due(&limit,0,7,&skipped)&&!oom_report_due(&limit,0,6+OOM_REPORT_INTERVAL_MS,&skipped),
		"repeated OOM events without a victim stay quiet within the interval"
	);
	check(
		oom_report_due(&limit,0,7+OOM_REPORT_INTERVAL_MS,&skipped)&&skipped==2&&
		!oom_report_due(&limit,0,8+OOM_REPORT_INTERVAL_MS,&skipped)&&!skipped,
		"the next OOM report counts the events left out before it"
	);
	check(
		oom_report_due(&limit,1,8+OOM_REPORT_INTERVAL_MS,&skipped)&&!skipped&&
		!oom_report_due(&limit,1,9+OOM_REPORT_INTERVAL_MS,&skipped),
		"the first OOM event after memory recovered is reported at once"
	);
	a=task_new();
	if(a)b=task_new();
	if(b)c=task_new();
	if(c)ma=mm_new();
	if(ma)mb=mm_new();
	if(mb)mc=mm_new();
	if(!mc){
		check(false,"create synthetic OOM candidates");
		goto out;
	}
	a->scope=b->scope=c->scope=TASK_USER;
	a->state=b->state=c->state=TASK_SLEEP;
	a->mm=ma,b->mm=mb,c->mm=mc;
	ma=mb=mc=NULL;
	/* The score path only reads this accounting; no page-table lie is made. */
	a->mm->mapped_pages=4;
	b->mm->mapped_pages=12;
	c->mm->mapped_pages=12;
	a->signals=b->signals=c->signals=(struct signal_state*)a;
	set[0]=a,set[1]=b,set[2]=c;
	check(oom_task_score(b,mm_page_total_count())>oom_task_score(a,mm_page_total_count()),"OOM score follows resident memory");
	v=oom_select_from(set,ARRAYLEN(set),NULL);
	check(v==b,"OOM selection breaks equal scores by lower pid");
	c->scope=TASK_KERN;
	check(!oom_task_eligible(c,NULL),"kernel tasks are not OOM candidates");
	c->scope=TASK_USER,c->is_idle=true;
	check(!oom_task_eligible(c,NULL),"idle tasks are not OOM candidates");
	c->is_idle=false,c->state=TASK_ZOMBIE;
	check(!oom_task_eligible(c,NULL),"exiting tasks are not OOM candidates");
	c->state=TASK_SLEEP,c->mm->refcnt=2;
	check(oom_task_score(c,mm_page_total_count())<oom_task_score(b,mm_page_total_count()),"a shared address space is charged by its releasable share");
	c->mm->refcnt=1;
	c->mm->oom_victim=true;
	check(!oom_task_eligible(c,NULL),"an address space already selected for OOM is skipped");
	c->mm->oom_victim=false;
	check(task_set_oom_score_adj(b,OOM_SCORE_ADJ_MIN)==0,"set the unkillable OOM adjustment");
	check(!oom_task_eligible(b,NULL),"oom_score_adj -1000 is unkillable");
	check(task_get_oom_score_adj(b,&adj)==0&&adj==OOM_SCORE_ADJ_MIN,"read the OOM adjustment back");
	check(
		task_set_oom_score_adj(b,OOM_SCORE_ADJ_MIN-1)==EINVAL&&task_set_oom_score_adj(b,OOM_SCORE_ADJ_MAX+1)==EINVAL,
		"reject an OOM adjustment outside the Linux range"
	);
	v=oom_select_from(set,ARRAYLEN(set),NULL);
	check(v==c,"selection skips an unkillable higher-scoring task");
	saved_pid=c->pid,c->pid=1;
	check(!oom_task_eligible(c,NULL),"PID 1 is never an OOM victim");
	c->pid=saved_pid;
	check(task_set_oom_score_adj(a,OOM_SCORE_ADJ_MAX)==0,"set a positive OOM adjustment");
	v=oom_select_from(set,ARRAYLEN(set),NULL);
	check(v==a,"a positive OOM adjustment changes victim selection");
	check(task_set_oom_score_adj(NULL,0)==EINVAL&&task_get_oom_score_adj(a,NULL)==EINVAL,"OOM adjustment accessors validate their task and output");
	out:
	/* The fake non-NULL signal marker is never owned by these test tasks. */
	if(a)a->signals=NULL;
	if(b)b->signals=NULL;
	if(c)c->signals=NULL;
	if(a&&a->mm)a->mm->mapped_pages=0;
	if(b&&b->mm)b->mm->mapped_pages=0;
	if(c&&c->mm)c->mm->mapped_pages=0;
	if(c&&c->mm)c->mm->refcnt=1;
	if(a)task_free(a);
	if(b)task_free(b);
	if(c)task_free(c);
	if(ma)mm_unref(ma);
	if(mb)mm_unref(mb);
	if(mc)mm_unref(mc);
}

struct oom_shared_mm_fixture{
	bool release;
};

static int oom_shared_mm_worker(void*arg){
	struct oom_shared_mm_fixture*fixture=arg;
	while(!__atomic_load_n(&fixture->release,__ATOMIC_ACQUIRE)){
		task_block(TASK_SLEEP);
		if(signal_pending_fatal(task_current()))break;
	}
	return 0;
}

void test_oom_shared_mm_recovery(void){
	struct oom_shared_mm_fixture fixture={0};
	task*a=NULL,*b=NULL,*survivor=NULL;
	mm_struct*mm=NULL;
	uintn_t address=0x3f200000;
	uint32_t value=0x5a3cc3a5;
	bool a_started=false,b_started=false,survivor_started=false,ready=false,handled;
	bool mm_victim=true;
	bool a_zombie=false,b_zombie=false,survivor_zombie=false;
	int join_a=-1,join_b=-1,join_survivor=-1;
	int code_a=-1,code_b=-1,code_survivor=-1;
	uint64_t deadline;
	if(!(mm=mm_new())||mm_map_area(
		mm,address,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0
	)!=0||mm_copy_to_user(mm,address,&value,sizeof(value))!=0){
		check(false,"create a resident address space for shared-mm OOM");
		goto out;
	}
	a=task_create_kernel_ex(
		"oom-shared-a",oom_shared_mm_worker,&fixture,
		TASK_PRIORITY_DEFAULT,false
	);
	b=task_create_kernel_ex(
		"oom-shared-b",oom_shared_mm_worker,&fixture,
		TASK_PRIORITY_DEFAULT,false
	);
	survivor=task_create_kernel_ex(
		"oom-shared-survivor",oom_shared_mm_worker,&fixture,
		TASK_PRIORITY_DEFAULT,false
	);
	if(!a||!b||!survivor||!(a->signals=signal_state_new())||
		!(b->signals=signal_state_new())||
		!(survivor->signals=signal_state_new())){
		check(false,"create task signals for shared-mm OOM");
		goto out;
	}
	a->scope=b->scope=TASK_USER;
	a->mm=mm_ref(mm);
	b->mm=mm_ref(mm);
	survivor->mm=mm_ref(mm);
	if(!a->mm||!b->mm||!survivor->mm||
		task_set_oom_score_adj(a,OOM_SCORE_ADJ_MAX)!=0||
		task_set_oom_score_adj(b,OOM_SCORE_ADJ_MAX)!=0){
		check(false,"prepare shared-mm tasks as OOM candidates");
		goto out;
	}
	a_started=task_start(a)==0;
	b_started=task_start(b)==0;
	survivor_started=task_start(survivor)==0;
	if(!a_started||!b_started||!survivor_started){
		check(false,"start shared-mm OOM tasks");
		goto out;
	}
	deadline=timer_read_milliseconds()+1000;
	while(timer_read_milliseconds()<deadline){
		sched_lock_acquire();
		ready=a->state==TASK_SLEEP&&!a->oncpu&&
			b->state==TASK_SLEEP&&!b->oncpu&&
			survivor->state==TASK_SLEEP&&!survivor->oncpu;
		sched_lock_release();
		if(ready)break;
		task_yield();
	}
	check(ready,"shared-mm OOM candidates reach a blocked test boundary");
	if(!ready)goto out;
	handled=oom_handle_allocation(0,MM_ALLOC_OOM);
	check(handled,"run an OOM event with two tasks sharing one address space");
	sched_lock_acquire();
	mm_victim=mm->oom_victim;
	a_zombie=a->state==TASK_ZOMBIE;
	b_zombie=b->state==TASK_ZOMBIE;
	survivor_zombie=survivor->state==TASK_ZOMBIE||
		survivor->state==TASK_DEAD;
	sched_lock_release();
	check(signal_pending(a)&&signal_pending(b),
		"OOM signals every selected user task sharing the selected address space");
	check(!mm_victim, "OOM clears the mm victim flag");
	check(a_zombie&&b_zombie,
		"OOM kills both selected user tasks sharing the selected mm");
	check(!survivor_zombie,
		"a protected sharer survives OOM for the shared address space");
out:
	__atomic_store_n(&fixture.release,true,__ATOMIC_RELEASE);
	if(a_started)task_wake(a);
	if(b_started)task_wake(b);
	if(survivor_started)task_wake(survivor);
	if(a_started)join_a=task_join(a,&code_a);
	else if(a)task_free(a);
	if(b_started)join_b=task_join(b,&code_b);
	else if(b)task_free(b);
	if(survivor_started)join_survivor=task_join(survivor,&code_survivor);
	else if(survivor)task_free(survivor);
	if(a_started&&b_started&&survivor_started)
		check(join_a==0&&join_b==0&&join_survivor==0&&
			!code_a&&!code_b&&!code_survivor,
			"shared-mm OOM workers exit cleanly after the fixture ends");
	if(mm)mm_unref(mm);
}

static int mm_exit_test_worker(void*arg){
	(void)arg;
	return 0;
}

void test_exit_releases_mm(void){
	task*t;
	mm_struct*mm;
	uintn_t base=0x38000000;
	page*resident;
	bool resident_pin=false;
	unsigned char value=0x5a;
	if(!(t=task_create_kernel_ex(
		"mm-exit",mm_exit_test_worker,NULL,
		TASK_PRIORITY_DEFAULT,false
	))||!(mm=mm_new())){
		check(false,"create a task address space for exit release");
		if(t)task_free(t);
		return;
	}
	if(mm_map_area(mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)!=0||mm_write_user(mm,base,&value,sizeof(value))!=0){
		check(false,"populate a task address space for exit release");
		mm_unref(mm);
		task_free(t);
		return;
	}
	uint8_t level=0;
	table_desc*leaf=mmu_lookup_map_in(mm->root,base,&level);
	resident=leaf&&leaf->valid&&level==MMU_LAST_LEVEL?phys_to_page(ADDR_FROM_PAGE(leaf->page)):NULL;
	check(resident!=NULL,"capture the resident page before task exit");
	if(resident)resident_pin=page_ref_inc(resident)>1;
	check(resident_pin,"pin the resident page against concurrent allocator reuse");
	t->mm=mm;
	t->scope=TASK_USER;
	if(task_start(t)!=0){
		check(false,"start the address-space release task");
		t->mm=NULL;
		if(resident_pin&&page_ref_dec(resident)==0)free_page(resident);
		mm_unref(mm);
		task_free(t);
		return;
	}
	for(;;){
		sched_lock_acquire();
		bool releasing=t->mm||t->mm_releasing;
		sched_lock_release();
		if(!releasing)break;
		task_yield();
	}
	check(
		resident_pin&&page_ref_read(resident)==1&&!page_owner_read(resident,NULL,NULL),
		"task exit releases the user mapping before the zombie is joined"
	);
	int released_ref=resident_pin?page_ref_dec(resident):-1;
	if(released_ref==0)free_page(resident);
	check(released_ref==0,"the released user page can return its final test reference");
	check(task_join(t,NULL)==0,"join a task after its address space was released");
}
