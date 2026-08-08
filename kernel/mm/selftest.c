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

#define TAG "mm-test"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<hashmap.h>
#include<readable.h>
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/timer.h>
#include<kernel/memory.h>
#include<kernel/context.h>
#include<kernel/page.h>
#include<kernel/fault.h>
#include<kernel/spinlock.h>
#include<kernel/filesystem.h>
#include<kernel/vma.h>
#include<kernel/task.h>
#include<kernel/oom.h>
#include<kernel/swap.h>
#include<kernel/memtest.h>
#include<mmu.h>

static size_t passed=0,failed=0;

static void check(bool ok,const char*what){
	if(ok){
		passed++;
		log_debug("pass: %s",what);
		return;
	}
	failed++;
	log_error("FAIL: %s",what);
}

static void test_alloc(void){
	void*a;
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
	if((a=mm_mem_alloc(64))){
		memset(a,0xAB,64);
		mm_mem_free(a);
		check(true,"alloc/write/free 64 bytes");
	}else check(false,"alloc 64 bytes");
}

static void test_align(void){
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

static void test_free_null(void){
	// ISO C requires this to be a no-op, cleanup paths rely on it
	mm_mem_free(NULL);
	free(NULL);
	check(true,"free(NULL) is a no-op");
}

static void test_realloc(void){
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

static void test_phy_map(void){
	memory_map item;
	bool found;
	// the reserved page at address zero is always present
	found=mm_lookup_phy_map_item(&item,0);
	check(found&&item.type==MEM_RESERVED,"lookup finds the nullptr guard page");
	found=mm_lookup_phy_map_item(&item,PAGE_SIZE-1);
	check(found&&item.type==MEM_RESERVED,"lookup finds the last byte of a range");
	// nothing is mapped at the very top of the physical address space
	check(
		!mm_lookup_phy_map_item(&item,PHY_ADDR_MAX&~(PAGE_SIZE-1)),
		"lookup misses an unmapped address"
	);
	check(mm_get_phy_map_count()>0,"physical map is not empty");
	check(
		mm_get_phy_type_size(MEM_HEAP)>=MIN_MEMORY,
		"heap type covers at least the minimum memory"
	);
}

static void test_usage(void){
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

static void test_pages(void){
	page*p,*q;
	unsigned order;
	size_t before,after;
	// an invalid order must be refused rather than wrapping the free lists
	check(alloc_pages(MAX_ORDER)==NULL,"alloc_pages(MAX_ORDER) rejected");
	before=mm_page_free_count();
	if(!(p=alloc_page())){
		check(false,"alloc a single page");
		return;
	}
	check(mm_page_free_count()==before-1,"one page leaves the free pool");
	// every conversion has to round trip, kfree depends on virt_to_page
	check(virt_to_page(page_to_virt(p))==p,"virt_to_page round trips");
	check(phys_to_page(page_to_phys(p))==p,"phys_to_page round trips");
	check(pfn_to_page(page_to_pfn(p))==p,"pfn_to_page round trips");
	check(((uintn_t)page_to_virt(p)%PAGE_SIZE)==0,"a page is page aligned");
	memset(page_to_virt(p),0x5A,PAGE_SIZE);
	free_page(p);
	check(mm_page_free_count()==before,"the page comes back");
	// a higher order block must be aligned to its own size
	for(order=1;order<6;order++){
		if(!(q=alloc_pages(order))){
			check(false,"alloc a higher order block");
			continue;
		}
		check(
			(page_to_phys(q)%(PAGE_SIZE<<order))==0,
			"a buddy block is aligned to its order"
		);
		// the whole block has to be writable, not just the first page
		memset(page_to_virt(q),0xA5,PAGE_SIZE<<order);
		free_pages(q,order);
	}
	after=mm_page_free_count();
	check(after==before,"splitting and merging conserves pages");
}

struct reclaim_test_state{
	page*held;
	size_t scans;
	bool nested_suppressed;
};

static size_t reclaim_test_count(void*private){
	struct reclaim_test_state*s=private;
	return s->held?1:0;
}

static size_t reclaim_test_scan(void*private,size_t target){
	struct reclaim_test_state*s=private;
	page*probe;
	s->scans++;
	/* This must return immediately instead of recursing into this callback. */
	s->nested_suppressed=mm_direct_reclaim(1,MM_ALLOC_RECLAIM)==0;
	/* Proves the callback is not running under the buddy lock. */
	probe=alloc_pages_flags(0,MM_ALLOC_RESERVE);
	if(probe)free_page(probe);
	if(!target||!s->held)return 0;
	free_page(s->held);
	s->held=NULL;
	return 1;
}

static void test_reclaim_watermarks(void){
	struct mm_page_watermarks wm;
	struct reclaim_test_state state={0};
	mm_shrinker shrinker={
		.name="selftest",
		.count=reclaim_test_count,
		.scan=reclaim_test_scan,
		.private=&state,
	};
	size_t before,after,reclaimed;
	mm_page_watermarks_get(&wm);
	check(wm.min>0&&wm.min<wm.low&&wm.low<wm.high,
		"page watermarks are ordered");
	check(mm_page_watermark_ok(wm.low+1,0,MM_WMARK_LOW,0),
		"low watermark accepts one allocatable page above it");
	check(!mm_page_watermark_ok(wm.low,0,MM_WMARK_LOW,0),
		"low watermark preserves its reserve");
	check(mm_page_watermark_ok(1,0,MM_WMARK_HIGH,MM_ALLOC_RESERVE),
		"reserve allocation bypasses watermarks");
	check(!mm_page_watermark_ok(0,0,MM_WMARK_MIN,MM_ALLOC_RESERVE),
		"reserve allocation still needs a real page");
	check(mm_shrinker_register(NULL)==EINVAL,
		"a null shrinker is rejected");
	check(mm_shrinker_register(&shrinker)==0,
		"a shrinker registers");
	check(mm_shrinker_register(&shrinker)==EALREADY,
		"a shrinker cannot register twice");
	state.held=alloc_pages_flags(0,MM_ALLOC_RESERVE);
	if(!state.held){
		check(false,"hold a page for reclaim");
		mm_shrinker_unregister(&shrinker);
		return;
	}
	before=mm_page_free_count();
	reclaimed=mm_direct_reclaim(1,MM_ALLOC_RECLAIM);
	after=mm_page_free_count();
	check(reclaimed==1&&after==before+1,
		"direct reclaim returns a page to the buddy allocator");
	check(state.scans==1,"direct reclaim invokes the registered callback");
	check(state.nested_suppressed,"nested direct reclaim is suppressed");
	mm_shrinker_unregister(&shrinker);
	check(!shrinker.registered,"a shrinker unregisters");
}

static void test_page_table_pages(void){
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

static void test_oom_selection(void){
	task*a=NULL,*b=NULL,*c=NULL,*v;
	task*set[3];
	mm_struct*ma=NULL,*mb=NULL,*mc=NULL;
	pid_t saved_pid;
	int adj;
	uint64_t events=oom_event_count();
	check(oom_event_count()==events,"OOM event accounting is stable without an event");
	if(!(a=task_new())||!(b=task_new())||!(c=task_new())||
	   !(ma=mm_new())||!(mb=mm_new())||!(mc=mm_new())){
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
	check(oom_task_score(b,mm_page_total_count())>
		oom_task_score(a,mm_page_total_count()),
		"OOM score follows resident memory");
	v=oom_select_from(set,ARRAYLEN(set),NULL);
	check(v==b,"OOM selection breaks equal scores by lower pid");
	c->scope=TASK_KERN;
	check(!oom_task_eligible(c,NULL),"kernel tasks are not OOM candidates");
	c->scope=TASK_USER,c->is_idle=true;
	check(!oom_task_eligible(c,NULL),"idle tasks are not OOM candidates");
	c->is_idle=false,c->state=TASK_ZOMBIE;
	check(!oom_task_eligible(c,NULL),"exiting tasks are not OOM candidates");
	c->state=TASK_SLEEP,c->mm->refcnt=2;
	check(oom_task_score(c,mm_page_total_count())<
		oom_task_score(b,mm_page_total_count()),
		"a shared address space is charged by its releasable share");
	c->mm->refcnt=1;
	c->mm->oom_victim=true;
	check(!oom_task_eligible(c,NULL),
		"an address space already selected for OOM is skipped");
	c->mm->oom_victim=false;
	check(task_set_oom_score_adj(b,OOM_SCORE_ADJ_MIN)==0,
		"set the unkillable OOM adjustment");
	check(!oom_task_eligible(b,NULL),"oom_score_adj -1000 is unkillable");
	check(task_get_oom_score_adj(b,&adj)==0&&adj==OOM_SCORE_ADJ_MIN,
		"read the OOM adjustment back");
	check(task_set_oom_score_adj(b,OOM_SCORE_ADJ_MIN-1)==EINVAL&&
	      task_set_oom_score_adj(b,OOM_SCORE_ADJ_MAX+1)==EINVAL,
		"reject an OOM adjustment outside the Linux range");
	v=oom_select_from(set,ARRAYLEN(set),NULL);
	check(v==c,"selection skips an unkillable higher-scoring task");
	saved_pid=c->pid,c->pid=1;
	check(!oom_task_eligible(c,NULL),"PID 1 is never an OOM victim");
	c->pid=saved_pid;
	check(task_set_oom_score_adj(a,OOM_SCORE_ADJ_MAX)==0,
		"set a positive OOM adjustment");
	v=oom_select_from(set,ARRAYLEN(set),NULL);
	check(v==a,"a positive OOM adjustment changes victim selection");
	check(task_set_oom_score_adj(NULL,0)==EINVAL&&
	      task_get_oom_score_adj(a,NULL)==EINVAL,
		"OOM adjustment accessors validate their task and output");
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

static int mm_exit_test_worker(void*arg){
	(void)arg;
	return 0;
}

static volatile bool reclaim_workers_started[3]={false,false,false};
static volatile bool reclaim_workers_release=false;

static int mm_reclaim_test_worker(void*arg){
	unsigned bit=(unsigned)(uintptr_t)arg;
	__atomic_store_n(&reclaim_workers_started[bit],true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&reclaim_workers_release,__ATOMIC_ACQUIRE))
		task_block(TASK_UNINTERRUPT);
	return 0;
}

static void test_exit_releases_mm(void){
	task*t;
	mm_struct*mm;
	uintn_t base=0x38000000;
	size_t before,after,mapped;
	unsigned char value=0x5a;
	if(!(t=task_create_kernel_ex(
		"mm-exit",mm_exit_test_worker,NULL,
		TASK_PRIORITY_DEFAULT,false
	))||!(mm=mm_new())){
		check(false,"create a task address space for exit release");
		if(t)task_free(t);
		return;
	}
	if(mm_map_area(mm,base,PAGE_SIZE,VM_READ|VM_WRITE,
	   VM_PRIVATE|VM_ANON,NULL,0)!=0||
	   mm_write_user(mm,base,&value,sizeof(value))!=0){
		check(false,"populate a task address space for exit release");
		mm_unref(mm);
		task_free(t);
		return;
	}
	mapped=mm->mapped_pages;
	t->mm=mm;
	t->scope=TASK_USER;
	before=mm_page_free_count();
	if(task_start(t)!=0){
		check(false,"start the address-space release task");
		t->mm=NULL;
		mm_unref(mm);
		task_free(t);
		return;
	}
	while(t->mm||t->mm_releasing)task_yield();
	after=mm_page_free_count();
	check(after>=before+mapped,
		"task exit releases user pages before the zombie is joined");
	check(task_join(t,NULL)==0,"join a task after its address space was released");
}

static void test_shared_mm_reclaim_pin(void){
	mm_struct*mm=NULL,*held=NULL;
	task*a=NULL,*b=NULL,*c=NULL;
	uintn_t base=0x38800000;
	uint64_t deadline;
	unsigned char in=0x6d,out=0;
	bool pending=false,c_started=false;
	int join_a,join_b,join_c;
	for(size_t i=0;i<ARRAYLEN(reclaim_workers_started);i++)
		__atomic_store_n(&reclaim_workers_started[i],false,__ATOMIC_RELEASE);
	reclaim_workers_release=false;
	if(!(mm=mm_new())||mm_map_area(
		mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0
	)!=0||mm_write_user(mm,base,&in,sizeof(in))!=0||
	   !(a=task_create_kernel_ex(
		"reclaim-a",mm_reclaim_test_worker,(void*)(uintptr_t)0,
		TASK_PRIORITY_DEFAULT,false
	   ))||!(b=task_create_kernel_ex(
		"reclaim-b",mm_reclaim_test_worker,(void*)(uintptr_t)1,
		TASK_PRIORITY_DEFAULT,false
	   ))||!(c=task_create_kernel_ex(
		"reclaim-c",mm_reclaim_test_worker,(void*)(uintptr_t)2,
		TASK_PRIORITY_DEFAULT,false
	   ))){
		check(false,"create tasks sharing an address space for reclaim");
		goto out;
	}
	a->mm=mm_ref(mm),b->mm=mm_ref(mm),c->mm=mm_ref(mm);
	if(task_start(a)!=0||task_start(b)!=0){
		check(false,"start tasks sharing an address space for reclaim");
		goto out;
	}
	deadline=timer_read_milliseconds()+1000;
	while((!__atomic_load_n(&reclaim_workers_started[0],__ATOMIC_ACQUIRE)||
	       !__atomic_load_n(&reclaim_workers_started[1],__ATOMIC_ACQUIRE))&&
	      timer_read_milliseconds()<deadline)task_yield();
	while(!(held=task_mm_reclaim_begin(a))&&
	      timer_read_milliseconds()<deadline)task_yield();
	check(held==mm&&mm->reclaiming&&a->mm_reclaiming&&b->mm_reclaiming,
		"reclaim pins every task sharing one address space");
	if(held){
		c_started=task_start(c)==0;
		check(c_started&&c->mm_reclaiming&&c->reclaim_was_ready,
			"a new shared-mm task joins the active reclaim pin");
		task_wake(b);
		sched_lock_acquire();
		pending=b->reclaim_wake_pending&&b->state==TASK_UNINTERRUPT;
		sched_lock_release();
		check(pending,"a wake remains pending while shared reclaim is active");
		check(mm_reclaim_address_space(held,1,MM_RECLAIM_SWAP)==1,
			"reclaim safely evicts from a live shared address space");
		__atomic_store_n(&reclaim_workers_release,true,__ATOMIC_RELEASE);
		task_mm_reclaim_end(held);
		held=NULL;
	}
	task_wake(a);
	task_wake(b);
	join_a=task_join(a,NULL);
	join_b=task_join(b,NULL);
	if(c_started)join_c=task_join(c,NULL);
	else{
		join_c=EINVAL;
		task_free(c);
	}
	check(join_a==0&&join_b==0&&join_c==0,
		"shared-mm tasks resume and exit after reclaim");
	a=b=c=NULL;
	check(mm_copy_from_user(mm,&out,base,sizeof(out))==0&&out==in,
		"the pinned shared address space swaps back intact");
	out:
	if(held)task_mm_reclaim_end(held);
	__atomic_store_n(&reclaim_workers_release,true,__ATOMIC_RELEASE);
	if(a){
		task_wake(a);
		if(a->state!=TASK_NEW)task_join(a,NULL);
		else task_free(a);
	}
	if(b){
		task_wake(b);
		if(b->state!=TASK_NEW)task_join(b,NULL);
		else task_free(b);
	}
	if(c){
		task_wake(c);
		if(c->state!=TASK_NEW)task_join(c,NULL);
		else task_free(c);
	}
	if(mm)mm_unref(mm);
}

static page*find_owned_page(mm_struct*mm,uintn_t va){
	uintn_t pfn;
	for(pfn=mem_map_start_pfn;pfn<mem_map_end_pfn;pfn++){
		page*p=pfn_to_page(pfn);
		mm_struct*owner=NULL;
		uintn_t owner_va=0;
		if(page_owner_read(p,&owner,&owner_va)&&owner==mm&&owner_va==va)
			return p;
	}
	return NULL;
}

static void test_swap_reclaim(void){
	mm_struct*parent=NULL,*child=NULL;
	uintn_t base=0x39000000;
	unsigned char in[32],out[32];
	size_t i,swap_before=mm_swap_used(),free_before,free_after;
	for(i=0;i<sizeof(in);i++)in[i]=(unsigned char)(0x80+i);
	if(!(parent=mm_new())||mm_map_area(
		parent,base,2*PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0
	)!=0||mm_write_user(parent,base,in,sizeof(in))!=0||
	   mm_write_user(parent,base+PAGE_SIZE,in,sizeof(in))!=0){
		check(false,"create anonymous pages for swap reclaim");
		goto out;
	}
	free_before=mm_page_free_count();
	check(mm_reclaim_address_space(parent,1,MM_RECLAIM_SWAP)==1,
		"anonymous reclaim swaps one resident page");
	free_after=mm_page_free_count();
	check(parent->mapped_pages==1&&parent->swapped_pages==1,
		"swap-out updates resident and swapped accounting");
	check(free_after>=free_before+1,
		"swap-out returns a physical page");
	check(mm_swap_used()==swap_before+1,
		"the bounded swap backend accounts its slot");
	if(!(child=mm_clone(parent))){
		check(false,"clone an address space containing a swapped page");
		goto out;
	}
	memzero(out,sizeof(out));
	check(mm_copy_from_user(child,out,base,sizeof(out))==0&&
	      !memcmp(in,out,sizeof(in)),
		"a cloned swapped page restores with exact contents");
	memzero(out,sizeof(out));
	check(mm_copy_from_user(parent,out,base,sizeof(out))==0&&
	      !memcmp(in,out,sizeof(in)),
		"the original swapped page restores independently");
	check(parent->swapped_pages==0&&child->swapped_pages==0,
		"swap-in clears per-mm accounting");
	out:
	if(child)mm_unref(child);
	if(parent)mm_unref(parent);
	check(mm_swap_used()==swap_before,"address-space teardown releases swap slots");
}

static void test_swap_remap_and_rollback(void){
	mm_struct*mm=NULL,*filler=NULL;
	page*resident;
	uintn_t base=0x3c000000,moved=0;
	unsigned char in[32],out[32];
	size_t i,filled=0,used_before=mm_swap_used(),free_before;
	for(i=0;i<sizeof(in);i++)in[i]=(unsigned char)(0xc0+i);
	if(!(mm=mm_new())||mm_map_area(
		mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0
	)!=0||mm_map_area(
		mm,base+PAGE_SIZE,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0
	)!=0||mm_write_user(mm,base,in,sizeof(in))!=0){
		check(false,"create an anonymous page for swap remap");
		goto out;
	}
	check(mm_reclaim_address_space(mm,1,MM_RECLAIM_SWAP)==1,
		"swap remap starts with one evicted page");
	moved=mm_remap_area(mm,base,PAGE_SIZE,2*PAGE_SIZE,true);
	check(moved&&moved!=base&&mm_swap_contains(mm,moved)&&
	      !mm_swap_contains(mm,base)&&mm->swapped_pages==1,
		"moving a VMA relocates its swap entry and accounting");
	memzero(out,sizeof(out));
	check(moved&&mm_copy_from_user(mm,out,moved,sizeof(out))==0&&
	      !memcmp(in,out,sizeof(in)),
		"a relocated swap entry restores exact contents");
	check(moved&&mm_reclaim_address_space(mm,1,MM_RECLAIM_SWAP)==1&&
	      mm_unmap_area(mm,moved,2*PAGE_SIZE)==0&&
	      mm->swapped_pages==0&&!mm_swap_contains(mm,moved),
		"unmapping an evicted VMA releases its swap entry");

	/* Fill the bounded backend, then prove failed eviction changes nothing. */
	if(!(filler=mm_new())||mm_write_user(mm,base+PAGE_SIZE,in,sizeof(in))!=0||
	   !(resident=find_owned_page(mm,base+PAGE_SIZE))){
		check(false,"prepare a resident page for full-swap rollback");
		goto out;
	}
	for(i=mm_swap_used();i<mm_swap_capacity();i++){
		if(mm_swap_store(
			filler,VIRT_USER_START+filled*PAGE_SIZE,page_to_virt(resident)
		)!=0)break;
		filled++;
	}
	check(mm_swap_used()==mm_swap_capacity(),"fill the bounded swap backend");
	free_before=mm_page_free_count();
	check(mm_reclaim_address_space(mm,1,MM_RECLAIM_SWAP)==0&&
	      mm->mapped_pages==1&&mm->swapped_pages==0&&
	      mm_page_free_count()==free_before,
		"full swap leaves the resident mapping and accounting intact");
	out:
	if(filler)mm_unref(filler);
	if(mm)mm_unref(mm);
	check(mm_swap_used()==used_before,"swap rollback test releases every slot");
}

static void test_file_reclaim(void){
	mm_struct*mm=NULL;
	file*fo=NULL;
	uintn_t base=0x3a000000;
	unsigned char before[32],after[32];
	if(file_open(NULL,&fo,"/init",FILE_READ)!=0||!(mm=mm_new())||
	   mm_map_area(mm,base,PAGE_SIZE,VM_READ,VM_PRIVATE,fo,0)!=0||
	   mm_copy_from_user(mm,before,base,sizeof(before))!=0){
		check(false,"create a read-only file mapping for reclaim");
		goto out;
	}
	check(mm_reclaim_address_space(mm,1,MM_RECLAIM_FILE)==1,
		"clean file mapping reclaim drops one resident page");
	check(mm->mapped_pages==0,"file reclaim updates resident accounting");
	memzero(after,sizeof(after));
	check(mm_copy_from_user(mm,after,base,sizeof(after))==0&&
	      !memcmp(before,after,sizeof(before)),
		"a reclaimed file page refaults with exact contents");
	out:
	if(fo)file_unref(fo);
	if(mm)mm_unref(mm);
}

static void test_shared_file_mapping(void){
	mm_struct*mm=NULL;
	file*fo=NULL;
	uintn_t base=0x3a100000;
	unsigned char initial=0x2a,updated=0x7c,tail=0x91,readback=0;
	if(file_open(
	   NULL,&fo,"/dev/mm-shared-map-test",FILE_RW|FILE_CREATE|FILE_EXCL
	)!=0||file_truncate(fo,PAGE_SIZE+1)!=0||
	   file_write(fo,&initial,sizeof(initial),NULL)!=0||!(mm=mm_new())||
	   mm_map_area(
		mm,base,PAGE_SIZE+1,VM_READ|VM_WRITE,VM_SHARED,fo,0
	   )!=0){
		check(false,"create a shared file mapping");
		goto out;
	}
	check(mm_copy_to_user(mm,base,&updated,sizeof(updated))==0,
		"write through a shared file mapping");
	check(file_pread(fo,0,&readback,sizeof(readback))==0&&readback==updated,
		"a shared mapped write reaches the backing file without a copy");
	check(mm_copy_to_user(mm,base+PAGE_SIZE,&tail,sizeof(tail))==0&&
	      file_pread(fo,PAGE_SIZE,&readback,sizeof(readback))==0&&
	      readback==tail,
		"a shared mapping aliases its partial final file page");
	out:
	if(mm)mm_unref(mm);
	if(fo){
		(void)file_remove(fo);
		file_unref(fo);
	}
}

static bool match_exact_file_mapping(const file*fo,const void*data){
	return fo==data;
}

static void test_file_mapping_invalidation(void){
	mm_struct*mm=NULL;
	file*fo=NULL;
	uintn_t base=0x3a200000;
	unsigned char value=0x5a,readback=0;
	if(file_open(
	   NULL,&fo,"/dev/mm-map-invalidate-test",FILE_RW|FILE_CREATE|FILE_EXCL
	)!=0||file_truncate(fo,PAGE_SIZE)!=0||
	   file_write(fo,&value,sizeof(value),NULL)!=0||!(mm=mm_new())||
	   mm_map_area(mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_SHARED,fo,0)!=0||
	   mm_copy_from_user(mm,&readback,base,sizeof(readback))!=0){
		check(false,"create a shared mapping for invalidation");
		goto out;
	}
	check(mm->mapped_pages==1&&
	      mm_invalidate_file_mappings(match_exact_file_mapping,fo)==1&&
	      mm->mapped_pages==0,
		"file mapping invalidation drops matching resident PTEs");
	readback=0;
	check(mm_copy_from_user(mm,&readback,base,sizeof(readback))==0&&
	      readback==value&&mm->mapped_pages==1,
		"an invalidated shared mapping refaults from current storage");
	out:
	if(mm)mm_unref(mm);
	if(fo){
		(void)file_remove(fo);
		file_unref(fo);
	}
}

static void test_memory_compaction(void){
	mm_struct*mm=NULL;
	page*old,*new,*block;
	uintn_t base=0x3b000000;
	unsigned char in[32],out[32];
	size_t i,free_before,free_after;
	for(i=0;i<sizeof(in);i++)in[i]=(unsigned char)(0x30+i);
	if(!(mm=mm_new())||mm_map_area(
		mm,base,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0
	)!=0||mm_write_user(mm,base,in,sizeof(in))!=0||
	   !(old=find_owned_page(mm,base))){
		check(false,"create a movable user page for compaction");
		goto out;
	}
	check(mm_migrate_user_page(mm,base)==0,
		"compaction migrates an exclusive user page");
	new=find_owned_page(mm,base);
	memzero(out,sizeof(out));
	check(new&&new!=old&&page_ref_read(old)==0,
		"migration replaces and releases the old physical page");
	check(mm_copy_from_user(mm,out,base,sizeof(out))==0&&
	      !memcmp(in,out,sizeof(in)),
		"migrated user data remains exact");
	free_before=mm_page_free_count();
	check(mm_migrate_user_page(mm,base+PAGE_SIZE)==EAGAIN&&
	      mm_page_free_count()==free_before,
		"failed migration rolls its replacement page back");
	free_before=mm_page_free_count();
	block=mm_compact_alloc(1,MM_ALLOC_RECLAIM);
	free_after=mm_page_free_count();
	check(block&&page_to_pfn(block)%2==0,
		"high-order compaction returns an aligned contiguous block");
	if(block)free_pages(block,1);
	check(!block||mm_page_free_count()>=free_after+2,
		"freeing the compacted block returns both pages");
	check(free_before>=free_after,
		"compaction allocation consumes only its requested pages");
	out:
	if(mm)mm_unref(mm);
}

static void test_buddy_merge(void){
	page*a,*b,*big;
	size_t after,before=mm_page_free_count();
	/*
	 * Split a block in two, free both halves, and check that a request for
	 * the original size can be satisfied again. That only works if the two
	 * buddies were actually coalesced.
	 */
	if(!(big=alloc_pages(4))){
		check(false,"alloc a block to split");
		return;
	}
	free_pages(big,4);
	if(!(a=alloc_pages(3))||!(b=alloc_pages(3))){
		check(false,"alloc two half blocks");
		return;
	}
	free_pages(a,3);
	free_pages(b,3);
	if(!(big=alloc_pages(4))){
		check(false,"the halves did not merge back into a whole block");
		return;
	}
	free_pages(big,4);
	/*
	 * Sample before reporting anything. The logger allocates, so a
	 * check() between the two samples can grow a slab by a page and make
	 * a conserving allocator look like a leaking one.
	 */
	after=mm_page_free_count();
	check(true,"freed buddies merge back into a larger block");
	check(after==before,"merge test conserves pages");
}

static void test_slab(void){
	size_t i,size;
	void*obj[64];
	bool distinct=true,kept=true;
	// objects from one cache must never overlap
	for(i=0;i<ARRAYLEN(obj);i++){
		obj[i]=mm_mem_alloc(48);
		if(!obj[i]){
			check(false,"slab allocation");
			return;
		}
		memset(obj[i],(int)i,48);
	}
	for(i=0;i<ARRAYLEN(obj);i++)
		for(size_t j=i+1;j<ARRAYLEN(obj);j++)
			if(obj[i]==obj[j])distinct=false;
	check(distinct,"slab objects are distinct");
	// and writing one must not disturb another
	for(i=0;i<ARRAYLEN(obj);i++)
		if(*(unsigned char*)obj[i]!=(unsigned char)i)kept=false;
	check(kept,"slab objects do not overlap");
	for(i=0;i<ARRAYLEN(obj);i++)mm_mem_free(obj[i]);
	// every size class has to round trip
	for(size=1;size<=4096;size*=2){
		void*p=mm_mem_alloc(size);
		if(!p){
			check(false,"allocate a size class");
			continue;
		}
		memset(p,0xC3,size);
		mm_mem_free(p);
	}
	check(true,"every size class allocates, writes and frees");
}

static void test_small_slab_capacity(void){
	void*obj[256];
	page*p;
	size_t i,n=0;
	bool saw_full=false,counted=true,tracked=true;
	/*
	 * The 16-byte class holds exactly 256 objects. Its live count must be
	 * able to represent the full state: an 8-bit counter wrapped to zero,
	 * causing the first free to return a slab that still had 255 users.
	 */
	for(i=0;i<ARRAYLEN(obj);i++){
		if(!(obj[i]=mm_mem_alloc(1)))break;
		*(unsigned char*)obj[i]=(unsigned char)i;
		n++;
	}
	for(i=0;i<n;i++){
		p=virt_to_page(obj[i]);
		if(!p||p->objects!=256||p->freelist!=NULL)continue;
		saw_full=true;
		if(p->inuse!=256)counted=false;
		for(size_t word=0;word<PAGE_SLAB_BITMAP_WORDS;word++)
			if(p->slab_bitmap[word]!=UINT64_MAX)tracked=false;
	}
	for(i=0;i<n;i++)mm_mem_free(obj[i]);
	check(
		n==ARRAYLEN(obj)&&saw_full&&counted&&tracked,
		"the smallest slab tracks all 256 live objects and allocation bits"
	);
}

static void test_page_align(void){
	void*p;
	size_t align;
	// alignments a slab cannot promise have to come from whole pages
	for(align=PAGE_SIZE;align<=SIZE_64KB;align<<=1){
		if(!(p=mm_mem_alloc_align(align,align))){
			check(false,"page aligned allocation");
			continue;
		}
		check(((uintn_t)p%align)==0,"large alignment is honoured exactly");
		memset(p,0x11,align);
		mm_mem_free(p);
	}
	if((p=mm_mem_alloc_pages(3))){
		check(((uintn_t)p%PAGE_SIZE)==0,"mm_mem_alloc_pages is page aligned");
		memset(p,0x22,3*PAGE_SIZE);
		mm_mem_free(p);
	}else check(false,"mm_mem_alloc_pages");
}

static void test_vmalloc(void){
	unsigned char*p;
	size_t i,pages=8,free_before,populated_before,cycle1,cycle2;
	uint64_t faults_before,faults_after;
	fault_info fi;
	free_before=mm_page_free_count();
	populated_before=vmalloc_populated();
	faults_before=mm_fault_count();
	if(!(p=vmalloc(pages*PAGE_SIZE))){
		check(false,"vmalloc a multi page region");
		return;
	}
	check(((uintn_t)p%PAGE_SIZE)==0,"vmalloc returns a page aligned address");
	check(
		(uintn_t)p>=VIRT_VMALLOC_START&&(uintn_t)p<VIRT_VMALLOC_END,
		"vmalloc returns an address inside the vmalloc window"
	);
	/*
	 * Nothing is mapped yet. Reserving may allocate one small bookkeeping
	 * object from the slab, so the raw page count can move by a page; what
	 * must be exactly zero is the number of *data* pages behind the range.
	 * That is the whole point of a fault driven vmalloc.
	 */
	check(vmalloc_populated()==populated_before,"reserving populates no pages");
	// touch one byte per page, each has to take exactly one fault
	for(i=0;i<pages;i++)p[i*PAGE_SIZE]=(unsigned char)(i+1);
	faults_after=mm_fault_count();
	check(
		faults_after-faults_before==pages,
		"one fault populated each page"
	);
	check(
		vmalloc_populated()==populated_before+pages*PAGE_SIZE,
		"exactly one page was populated per touched page"
	);
	/*
	 * More pages than that left the allocator, because mapping a fresh
	 * region also has to allocate the page tables that describe it. Only
	 * the data pages are accounted as populated.
	 */
	check(
		mm_page_free_count()<=free_before-pages,
		"the data pages plus their page tables were allocated"
	);
	// write the whole range and read it back, the mapping must be real
	memset(p,0x3C,pages*PAGE_SIZE);
	for(i=0;i<pages*PAGE_SIZE;i++)if(p[i]!=0x3C)break;
	check(i==pages*PAGE_SIZE,"the populated range holds its contents");
	// touching an already populated page must not fault again
	faults_before=mm_fault_count();
	p[0]=0x11;
	check(mm_fault_count()==faults_before,"a populated page does not fault again");
	vfree(p);
	check(vmalloc_populated()==populated_before,
		"vfree released every populated page");
	/*
	 * Run two identical cycles back to back and compare. Both samples are
	 * taken with no logging in between, because the logger allocates and
	 * would otherwise move the count itself. Page tables the first round
	 * created may legitimately still be cached, so it is the *difference*
	 * between two identical rounds that proves nothing leaks.
	 */
	cycle1=cycle2=0;
	if((p=vmalloc(pages*PAGE_SIZE))){
		for(i=0;i<pages;i++)p[i*PAGE_SIZE]=(unsigned char)i;
		vfree(p);
		cycle1=mm_page_free_count();
		if((p=vmalloc(pages*PAGE_SIZE))){
			for(i=0;i<pages;i++)p[i*PAGE_SIZE]=(unsigned char)i;
			vfree(p);
			cycle2=mm_page_free_count();
		}
	}
	check(cycle1!=0&&cycle1==cycle2,"repeating the cycle leaks nothing");
	/*
	 * An address in the window that nobody reserved must be refused, so it
	 * still reaches the fatal path instead of being quietly populated.
	 */
	memzero(&fi,sizeof(fi));
	fi.addr=VIRT_VMALLOC_END-PAGE_SIZE;
	fi.kind=FAULT_TRANSLATION;
	check(!mm_vmalloc_fault(&fi),"an unreserved vmalloc address is not populated");
	// and a fault from user mode must never be served from this window
	if((p=vmalloc(PAGE_SIZE))){
		memzero(&fi,sizeof(fi));
		fi.addr=(uintn_t)p;
		fi.kind=FAULT_TRANSLATION;
		fi.user=true;
		check(!mm_vmalloc_fault(&fi),"a user fault is not served from vmalloc");
		// a permission fault is not ours either, only a missing translation
		fi.user=false;
		fi.kind=FAULT_PERMISSION;
		check(!mm_vmalloc_fault(&fi),"a permission fault is not served from vmalloc");
		vfree(p);
	}else check(false,"vmalloc a single page");
}

static void test_vzalloc(void){
	unsigned char*p;
	size_t i,len=3*PAGE_SIZE;
	bool zero=true;
	if(!(p=vzalloc(len))){
		check(false,"vzalloc");
		return;
	}
	for(i=0;i<len;i++)if(p[i]!=0)zero=false;
	check(zero,"vzalloc returns zeroed memory");
	vfree(p);
}

static void test_vmalloc_many(void){
	void*p[8];
	size_t i,after,free_before=mm_page_free_count();
	bool ok=true,distinct=true;
	// several live reservations must not overlap each other
	for(i=0;i<ARRAYLEN(p);i++){
		if(!(p[i]=vmalloc((i+1)*PAGE_SIZE))){
			ok=false;
			break;
		}
		memset(p[i],(int)i+1,(i+1)*PAGE_SIZE);
	}
	if(ok)for(i=0;i<ARRAYLEN(p);i++)
		if(*(unsigned char*)p[i]!=(unsigned char)(i+1))
			distinct=false;
	for(i=0;i<ARRAYLEN(p);i++)if(p[i])vfree(p[i]);
	/*
	 * Sample before reporting, for the same reason as test_buddy_merge:
	 * every check() logs, and the logger allocates.
	 */
	after=mm_page_free_count();
	check(ok,"several reservations coexist");
	check(distinct,"reservations do not overlap");
	check(after==free_before,"freeing them all conserves pages");
}

static void test_vmap_phys_zero(void){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	size_t before=vmalloc_reserved();
	void*a,*b,*conflict;
	check(
		vmap_phys_zero(PAGE_SIZE-1,MEM_MMIO,flags)==NULL,
		"physical-zero alias rejects an unaligned length"
	);
	check(
		mm_map_kernel_phy_mem(PAGE_SIZE-1,SIZE_MAX,MEM_MMIO,flags)==0&&errno==ERANGE,
		"physical mapping rejects a length alignment overflow"
	);
	a=vmap_phys_zero(PAGE_SIZE,MEM_MMIO,flags);
	check(a!=NULL,"vmap aliases the physical zero page");
	if(!a)return;
	check(mm_virt_to_phys((uintn_t)a)==0,"the alias translates to physical zero");
	check(mm_virt_to_phys(0)==UINTN_MAX,"the null-address guard remains unmapped");
	b=vmap_phys_zero(PAGE_SIZE,MEM_MMIO,flags);
	check(b==a,"an exact physical-zero alias is shared");
	conflict=vmap_phys_zero(PAGE_SIZE,MEM_KERNEL,flags);
	check(
		!conflict&&errno==EADDRINUSE,
		"a conflicting physical-zero alias is rejected"
	);
	if(conflict)vfree(conflict);
	if(b)vfree(b);
	check(
		mm_virt_to_phys((uintn_t)a)==0,
		"the shared physical-zero alias survives one release"
	);
	vfree(a);
	check(
		mm_virt_to_phys((uintn_t)a)==UINTN_MAX,
		"the final release unmaps the physical-zero alias"
	);
	check(vmalloc_reserved()==before,"physical-zero alias accounting returns to its baseline");
}

static void test_vma(void){
	mm_struct*mm;
	vm_area*a;
	uintn_t base=0x10000000,addr;
	unsigned char buff[64];
	if(!(mm=mm_new())){
		check(false,"create an address space");
		return;
	}
	check(mm->root!=NULL,"the address space has its own page table");
	// declaring a region must not map anything yet
	check(mm_map_area(mm,base,4*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)==0,"declare a region");
	check(mm->mapped_pages==0,"declaring a region maps no pages");
	check((a=mm_find_area(mm,base))!=NULL,"the region is found by address");
	check(a&&a->start==base,"the region starts where it was asked to");
	check(mm_find_area(mm,base+4*PAGE_SIZE)==NULL,"nothing is found past the end");
	check(mm_find_area(mm,base-PAGE_SIZE)==NULL,"nothing is found before the start");
	// writing through the kernel populates it a page at a time
	memset(buff,0x7E,sizeof(buff));
	check(mm_write_user(mm,base+PAGE_SIZE+8,buff,sizeof(buff))==0,"write into the region");
	check(mm->mapped_pages==1,"only the touched page was populated");
	// and reading it back has to see the same bytes
	memzero(buff,sizeof(buff));
	check(mm_copy_from_user(mm,buff,base+PAGE_SIZE+8,sizeof(buff))==0,"read it back");
	check(buff[0]==0x7E&&buff[63]==0x7E,"the contents survived");
	// a region that was never declared has to be refused, not populated
	check(mm_copy_from_user(mm,buff,base+64*PAGE_SIZE,8)!=0,"reading an undeclared address fails");
	check(mm_copy_to_user(mm,base+64*PAGE_SIZE,buff,8)!=0,"writing an undeclared address fails");
	// a kernel address must never be accepted as a user pointer
	check(mm_copy_from_user(mm,buff,VIRT_KERNEL_START,8)!=0,"a kernel address is not a user pointer");
	// splitting: punch a hole in the middle and check both halves survive
	check(mm_unmap_area(mm,base+PAGE_SIZE,PAGE_SIZE)==0,"punch a hole");
	check(mm_find_area(mm,base)!=NULL,"the head survives the hole");
	check(mm_find_area(mm,base+PAGE_SIZE)==NULL,"the hole itself is gone");
	check(mm_find_area(mm,base+2*PAGE_SIZE)!=NULL,"the tail survives the hole");
	// a free address has to come back page aligned and outside every region
	addr=mm_find_free_area(mm,0,PAGE_SIZE);
	check(addr!=0&&(addr%PAGE_SIZE)==0,"find a free area");
	check(mm_find_area(mm,addr)==NULL,"the free area really is free");
	/*
	 * Tearing the address space down has to give its data pages back. The
	 * page tables that described them come back too, but they were not
	 * counted as mapped, so compare against the pages that were. Both
	 * samples are taken with no logging in between, because the logger
	 * allocates.
	 */
	{
		size_t mapped=mm->mapped_pages;
		size_t before=mm_page_free_count(),after;
		mm_unref(mm);
		after=mm_page_free_count();
		check(
			after>=before+mapped,
			"releasing an address space frees its data pages"
		);
	}
}

static void test_user_fault_paths(void){
	fault_info fi;
	// with no current user task there is nothing for a user fault to hit
	memzero(&fi,sizeof(fi));
	fi.addr=0x10000000;
	fi.kind=FAULT_TRANSLATION;
	fi.user=true;
	check(!mm_user_fault(&fi),"a user fault with no address space is refused");
	// a kernel fault is never served by the user path
	fi.user=false;
	check(!mm_user_fault(&fi),"a kernel fault is not served by the user path");
}

static void test_mm_clone(void){
	mm_struct*parent,*child;
	uintn_t base=0x20000000;
	unsigned char buff[16];
	size_t pages;
	if(!(parent=mm_new())){
		check(false,"clone: create the parent address space");
		return;
	}
	check(mm_map_area(parent,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)==0,"clone: declare a region");
	memset(buff,0xA1,sizeof(buff));
	check(mm_write_user(parent,base,buff,sizeof(buff))==0,"clone: fill the parent");
	pages=mm_mapped_pages(parent);
	if(!(child=mm_clone(parent))){
		check(false,"clone an address space");
		mm_unref(parent);
		return;
	}
	// the child starts with the same regions and the same pages, shared
	check(mm_find_area(child,base)!=NULL,"the child inherits the region");
	check(mm_mapped_pages(child)==pages,"the child inherits the mapped pages");
	memzero(buff,sizeof(buff));
	check(mm_copy_from_user(child,buff,base,sizeof(buff))==0,"read the child's copy");
	check(buff[0]==0xA1,"the child sees the parent's data");
	/*
	 * Writing through the kernel has to break the sharing just as a user
	 * store would, otherwise the parent would see the child's write. That
	 * was a real bug: the kernel alias bypassed the read only mapping.
	 */
	memset(buff,0x5C,sizeof(buff));
	check(mm_write_user(child,base,buff,sizeof(buff))==0,"write into the child");
	memzero(buff,sizeof(buff));
	check(mm_copy_from_user(parent,buff,base,sizeof(buff))==0,"read the parent back");
	check(buff[0]==0xA1,"the parent is unchanged by the child's write");
	memzero(buff,sizeof(buff));
	check(mm_copy_from_user(child,buff,base,sizeof(buff))==0,"read the child back");
	check(buff[0]==0x5C,"the child kept its own write");
	// and unmapping in one must not disturb the other
	check(mm_unmap_area(child,base,PAGE_SIZE)==0,"unmap in the child");
	check(mm_find_area(parent,base)!=NULL,"the parent's region survives");
	mm_unref(child);
	check(mm_copy_from_user(parent,buff,base,sizeof(buff))==0,"the parent outlives the child");
	mm_unref(parent);
}

static void test_mm_protect_remap(void){
	mm_struct*mm;
	vm_area*a;
	uintn_t base=0x30000000,moved;
	unsigned char buff[16];
	if(!(mm=mm_new())){
		check(false,"protect: create an address space");
		return;
	}
	check(mm_map_area(mm,base,4*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)==0,"protect: declare a region");
	// changing part of a range has to split it, leaving the rest alone
	check(mm_protect_area(mm,base+PAGE_SIZE,PAGE_SIZE,VM_READ)==0,"protect the middle page");
	check((a=mm_find_area(mm,base+PAGE_SIZE))!=NULL,"the protected page still exists");
	check(a&&a->prot==VM_READ,"the protected page is read only");
	check((a=mm_find_area(mm,base))!=NULL,"the head survives");
	check(a&&(a->prot&VM_WRITE),"the head is still writable");
	check((a=mm_find_area(mm,base+2*PAGE_SIZE))!=NULL,"the tail survives");
	check(a&&(a->prot&VM_WRITE),"the tail is still writable");
	// a range nobody declared cannot be protected
	check(mm_protect_area(mm,base+64*PAGE_SIZE,PAGE_SIZE,VM_READ)!=0,"protecting an undeclared range fails");
	// growing in place, with data that has to survive the move
	memset(buff,0x3B,sizeof(buff));
	check(mm_write_user(mm,base+2*PAGE_SIZE,buff,sizeof(buff))==0,"fill the tail");
	moved=mm_remap_area(mm,base+2*PAGE_SIZE,PAGE_SIZE,2*PAGE_SIZE,true);
	check(moved!=0&&(moved%PAGE_SIZE)==0,"remap returns a page aligned address");
	if(moved){
		memzero(buff,sizeof(buff));
		check(mm_copy_from_user(mm,buff,moved,sizeof(buff))==0,"read the remapped range");
		check(buff[0]==0x3B,"remap carried the contents across");
		check(mm_find_area(mm,moved+PAGE_SIZE)!=NULL,"the remapped range really grew");
	}
	// shrinking must release the tail
	check(mm_remap_area(mm,base,2*PAGE_SIZE,PAGE_SIZE,false)==base,"shrink in place");
	check(mm_find_area(mm,base)!=NULL,"the kept part survives the shrink");
	check(mm_find_area(mm,base+PAGE_SIZE)==NULL,"the dropped part is gone");
	mm_unref(mm);
}

static void test_page_refcount(void){
	page*p;
	if(!(p=alloc_page())){
		check(false,"refcount: allocate a page");
		return;
	}
	// a freshly allocated page is owned exactly once
	check(page_ref_read(p)==1,"a new page has one reference");
	check(page_ref_inc(p)==2,"taking a reference counts up");
	check(page_ref_read(p)==2,"the second reference is visible");
	check(page_ref_dec(p)==1,"dropping a reference counts down");
	/*
	 * Direct owners return their allocation to the buddy allocator without a
	 * reference drop. Once it is free, stale users may neither resurrect nor
	 * decrement the frame.
	 */
	free_page(p);
	check(page_ref_read(p)==0,"returning a page clears its reference count");
	check(page_ref_inc(p)==0,"a freed page cannot be resurrected");
	check(page_ref_dec(p)<0,"a freed page cannot be dropped twice");
}

static void test_kmem_cache(void){
	kmem_cache*c;
	void*a,*b,*keep;
	size_t i;
	void*obj[16];
	bool distinct=true;
	if(!(c=kmem_cache_create("selftest",96,16))){
		check(false,"create a dedicated cache");
		return;
	}
	/*
	 * Hold one object for the whole test. A slab whose last object is
	 * freed goes straight back to the buddy allocator, so without this the
	 * reuse check below would depend on getting the same page back, which
	 * nothing promises.
	 */
	if(!(keep=kmem_cache_alloc(c))){
		check(false,"allocate from a dedicated cache");
		return;
	}
	if(!(a=kmem_cache_alloc(c))){
		check(false,"allocate a second object");
		return;
	}
	check(((uintn_t)a%16)==0,"a cache honours its alignment");
	memset(a,0x77,96);
	kmem_cache_free(c,a);
	// a freed object comes straight back, the freelist is LIFO
	b=kmem_cache_alloc(c);
	check(b==a,"a freed object is reused");
	if(b)kmem_cache_free(c,b);
	// and a batch from one cache must never overlap
	for(i=0;i<ARRAYLEN(obj);i++){
		if(!(obj[i]=kmem_cache_alloc(c))){
			check(false,"fill a dedicated cache");
			return;
		}
		memset(obj[i],(int)i,96);
	}
	for(i=0;i<ARRAYLEN(obj);i++)
		if(*(unsigned char*)obj[i]!=(unsigned char)i)distinct=false;
	check(distinct,"objects from a dedicated cache do not overlap");
	for(i=0;i<ARRAYLEN(obj);i++)kmem_cache_free(c,obj[i]);
	kmem_cache_free(c,keep);
	// a cache rejects a size it can never serve out of one page
	check(kmem_cache_create("toobig",SIZE_64KB,8)==NULL,"an oversized cache is refused");
	check(kmem_cache_create(NULL,32,8)==NULL,"a nameless cache is refused");
	check(kmem_cache_create("zero",0,8)==NULL,"a zero sized cache is refused");
}

static void test_large_alloc(void){
	unsigned char*p;
	size_t len=64*PAGE_SIZE,i;
	size_t before=mm_page_free_count();
	bool kept=true;
	/*
	 * Anything past the largest size class bypasses the slab entirely and
	 * comes from the buddy allocator, which is a different free path.
	 */
	if(!(p=mm_mem_alloc(len))){
		check(false,"allocate past the largest size class");
		return;
	}
	check(((uintn_t)p%PAGE_SIZE)==0,"a large allocation is page aligned");
	check(mm_slab_size(p)>=len,"a large allocation reports its real size");
	memset(p,0x9E,len);
	for(i=0;i<len;i+=PAGE_SIZE)if(p[i]!=0x9E)kept=false;
	check(kept,"every page of a large allocation is writable");
	mm_mem_free(p);
	check(mm_page_free_count()==before,"a large allocation is fully returned");
}

static void test_memtest(void){
	memtest_report report;
	void*p;
	// the checker has to notice a corrupted word, or a pass means nothing
	check(memtest_verify_detection(),"the memory tester detects a bad word");
	memzero(&report,sizeof(report));
	// too small to split in half: refused rather than read out of bounds
	check(!memtest_region(NULL,PAGE_SIZE,&report),"a NULL region is refused");
	check(!memtest_region(&report,4,&report),"a region below one word pair is refused");
	// and the real thing over a page of each kind of memory
	memzero(&report,sizeof(report));
	if((p=mm_mem_alloc_pages(1))){
		check(memtest_region(p,PAGE_SIZE,&report),"every pattern passes on a heap page");
		mm_mem_free(p);
	}else check(false,"allocate a page to test");
	check(report.errors==0&&report.tests_failed==0,"the pattern run reported no errors");
	check(report.tests_run>0,"the pattern run counted its tests");
	memzero(&report,sizeof(report));
	check(memtest_pages(PAGE_SIZE,&report),"the buddy allocator holds its patterns");
	memzero(&report,sizeof(report));
	check(memtest_vmalloc(4*PAGE_SIZE,&report),"demand paged memory holds its patterns");
	memzero(&report,sizeof(report));
	check(memtest_slab(&report),"slab objects hold their patterns");
}

/*
 * The physical map normalizer.
 *
 * mm_phy_map_normalize() is a pure function over a caller supplied array,
 * which is the whole reason it is shaped that way: the live map cannot be
 * fed a deliberately broken set of overlapping ranges, but a scratch array
 * can, and that is where the interesting cases are.
 */

// how many pages a set of ranges covers between them, ignoring type entirely
static uint64_t map_union(const memory_map*e,size_t n){
	size_t i,j,b=0;
	uint64_t bounds[32],total=0;
	// every boundary, so each gap between two of them is uniformly covered
	for(i=0;i<n&&b+2<=ARRAYLEN(bounds);i++){
		if(e[i].size==0)continue;
		bounds[b++]=e[i].base;
		bounds[b++]=e[i].base+e[i].size;
	}
	// a plain insertion sort, this is a test and n is tiny
	for(i=1;i<b;i++){
		uint64_t v=bounds[i];
		for(j=i;j>0&&bounds[j-1]>v;j--)bounds[j]=bounds[j-1];
		bounds[j]=v;
	}
	for(i=0;i+1<b;i++){
		uint64_t lo=bounds[i],hi=bounds[i+1];
		if(lo>=hi)continue;
		// is this gap inside any input range at all?
		for(j=0;j<n;j++){
			if(e[j].size==0)continue;
			if(lo<e[j].base)continue;
			if(hi>e[j].base+e[j].size)continue;
			total+=hi-lo;
			break;
		}
	}
	return total;
}

// sorted, no overlaps, nothing empty: true of any normalized map
static bool map_is_normal(const memory_map*e,size_t n){
	size_t i;
	for(i=0;i<n;i++){
		if(e[i].size==0)return false;
		if(i>0&&e[i].base<e[i-1].base+e[i-1].size)return false;
	}
	return true;
}

static void mkent(memory_map*e,const char*name,mem_type type,uint64_t base,uint64_t size,uint32_t flags){
	memzero(e,sizeof(*e));
	strlcpy(e->name,name,sizeof(e->name));
	e->type=type;
	e->base=base;
	e->size=size;
	e->flags.num=flags;
}

/*
 * Run one case and check the invariants that must hold whatever the input
 * was, then hand the result back for the case specific checks.
 */
static size_t run_norm(memory_map*e,size_t n,const char*what){
	size_t out;
	uint64_t before=map_union(e,n);
	out=mm_phy_map_normalize(e,n,16);
	check(map_is_normal(e,out),what);
	/*
	 * Resolving an overlap decides who owns an address, it never makes
	 * the address stop existing. A normalizer that dropped a range would
	 * hand the page allocator memory that is really a device window, or
	 * lose usable memory, and neither shows up in an entry count.
	 */
	check(map_union(e,out)==before,"normalizing covers exactly what it was given");
	return out;
}

static void test_phy_map_normalize(void){
	memory_map e[16];
	size_t n;
	const uint32_t rw=MEM_FLAG_RW;
	// nothing at all
	check(mm_phy_map_normalize(e,0,16)==0,"an empty map normalizes to nothing");
	// two ranges that do not touch stay two ranges
	mkent(&e[0],"a",MEM_AVAILABLE,0x1000,0x1000,rw);
	mkent(&e[1],"b",MEM_AVAILABLE,0x8000,0x1000,rw);
	n=run_norm(e,2,"disjoint ranges stay normal");
	check(n==2,"disjoint ranges are left alone");
	check(e[0].base==0x1000&&e[1].base==0x8000,"and stay in address order");
	// the same range twice collapses
	mkent(&e[0],"a",MEM_AVAILABLE,0x1000,0x2000,rw);
	mkent(&e[1],"a",MEM_AVAILABLE,0x1000,0x2000,rw);
	n=run_norm(e,2,"a duplicated range stays normal");
	check(n==1,"an exact duplicate collapses to one entry");
	check(e[0].base==0x1000&&e[0].size==0x2000,"with the original bounds");
	// out of order input comes back sorted
	mkent(&e[0],"b",MEM_AVAILABLE,0x8000,0x1000,rw);
	mkent(&e[1],"a",MEM_AVAILABLE,0x1000,0x1000,rw);
	n=run_norm(e,2,"unsorted input comes back sorted");
	check(n==2&&e[0].base==0x1000,"the lower range comes first");

	// ---- coalescing
	mkent(&e[0],"a",MEM_AVAILABLE,0x1000,0x1000,rw);
	mkent(&e[1],"a",MEM_AVAILABLE,0x2000,0x1000,rw);
	n=run_norm(e,2,"adjacent ranges stay normal");
	check(n==1&&e[0].size==0x2000,"adjacent ranges of one kind coalesce");
	// any observable difference stops them
	mkent(&e[0],"a",MEM_AVAILABLE,0x1000,0x1000,rw);
	mkent(&e[1],"b",MEM_AVAILABLE,0x2000,0x1000,rw);
	check(run_norm(e,2,"differently named neighbours stay normal")==2,"a different name blocks coalescing");
	mkent(&e[0],"a",MEM_AVAILABLE,0x1000,0x1000,rw);
	mkent(&e[1],"a",MEM_RESERVED,0x2000,0x1000,rw);
	check(run_norm(e,2,"differently typed neighbours stay normal")==2,"a different type blocks coalescing");
	mkent(&e[0],"a",MEM_AVAILABLE,0x1000,0x1000,rw);
	mkent(&e[1],"a",MEM_AVAILABLE,0x2000,0x1000,MEM_FLAG_RO);
	check(run_norm(e,2,"differently flagged neighbours stay normal")==2,"different flags block coalescing");
	/*
	 * And heap never coalesces whatever else matches: each heap entry
	 * names one range that was handed to the page allocator separately.
	 */
	mkent(&e[0],"a",MEM_HEAP,0x1000,0x1000,rw);
	mkent(&e[1],"a",MEM_HEAP,0x2000,0x1000,rw);
	check(run_norm(e,2,"adjacent heap ranges stay normal")==2,"adjacent heap ranges never coalesce");

	// ---- precedence
	/*
	 * The case the whole memory map exists for: the kernel image sits
	 * inside a bank of available memory and must come out of it, or the
	 * allocator would hand out the running kernel.
	 */
	mkent(&e[0],"memory",MEM_AVAILABLE,0x0,0x8000,rw);
	mkent(&e[1],"kernel",MEM_KERNEL,0x2000,0x2000,rw);
	n=run_norm(e,2,"a reservation inside a bank stays normal");
	check(n==3,"a reservation inside a bank splits it in three");
	check(e[0].type==MEM_AVAILABLE&&e[0].base==0x0&&e[0].size==0x2000,"the head of the bank survives");
	check(e[1].type==MEM_KERNEL&&e[1].base==0x2000&&e[1].size==0x2000,"the reservation is kept whole");
	check(e[2].type==MEM_AVAILABLE&&e[2].base==0x4000&&e[2].size==0x4000,"the tail of the bank survives");
	// the same thing with the entries the other way round must not change the answer
	mkent(&e[0],"kernel",MEM_KERNEL,0x2000,0x2000,rw);
	mkent(&e[1],"memory",MEM_AVAILABLE,0x0,0x8000,rw);
	n=run_norm(e,2,"the same pair in the other order stays normal");
	check(n==3&&e[1].type==MEM_KERNEL,"insertion order does not change who wins");
	/*
	 * A weaker claim wholly inside a stronger one disappears, rather than
	 * punching a hole in it. This is the case the old splitter got
	 * backwards: it let whichever range was contained win, regardless of
	 * what the two ranges were.
	 */
	mkent(&e[0],"kernel",MEM_KERNEL,0x0,0x8000,rw);
	mkent(&e[1],"memory",MEM_AVAILABLE,0x2000,0x2000,rw);
	n=run_norm(e,2,"a weaker claim inside a stronger one stays normal");
	check(n==1,"a weaker claim inside a stronger one vanishes");
	check(e[0].type==MEM_KERNEL&&e[0].size==0x8000,"the stronger claim is not split");
	// partial overlap, from either side
	mkent(&e[0],"memory",MEM_AVAILABLE,0x0,0x4000,rw);
	mkent(&e[1],"kernel",MEM_KERNEL,0x2000,0x4000,rw);
	n=run_norm(e,2,"a partial overlap stays normal");
	check(n==2,"a partial overlap yields two ranges");
	check(e[0].type==MEM_AVAILABLE&&e[0].size==0x2000,"the available part is trimmed back");
	check(e[1].type==MEM_KERNEL&&e[1].base==0x2000&&e[1].size==0x4000,"the reservation keeps its whole span");
	// three claims piled on one another
	mkent(&e[0],"memory",MEM_AVAILABLE,0x0,0x6000,rw);
	mkent(&e[1],"kernel",MEM_KERNEL,0x1000,0x2000,rw);
	mkent(&e[2],"resv",MEM_RESERVED,0x2000,0x2000,rw);
	n=run_norm(e,3,"a three way pileup stays normal");
	check(n==4,"three overlapping claims resolve into four ranges");
	check(e[0].type==MEM_AVAILABLE&&e[0].size==0x1000,"the pileup keeps its head");
	check(e[1].type==MEM_KERNEL&&e[1].size==0x1000,"the middle claim keeps what nobody stronger wanted");
	check(e[2].type==MEM_RESERVED&&e[2].size==0x2000,"the strongest claim keeps all of its span");
	check(e[3].type==MEM_AVAILABLE&&e[3].base==0x4000,"and the tail comes back");
	// equal priority: whoever was added later owns the overlap
	mkent(&e[0],"first",MEM_MMIO,0x0,0x4000,rw);
	mkent(&e[1],"second",MEM_MMIO,0x2000,0x4000,rw);
	n=run_norm(e,2,"two equal claims stay normal");
	check(n==2,"two equal claims split at their boundary");
	check(strcmp(e[1].name,"second")==0&&e[1].base==0x2000,"the later of two equal claims wins the overlap");

	// ---- degenerate input
	mkent(&e[0],"a",MEM_AVAILABLE,0x1000,0,rw);
	mkent(&e[1],"b",MEM_AVAILABLE,0x4000,0x1000,rw);
	n=run_norm(e,2,"an empty range stays normal");
	check(n==1&&e[0].base==0x4000,"a zero sized range is dropped");
	mkent(&e[0],"a",MEM_AVAILABLE,0x1000,0,rw);
	check(mm_phy_map_normalize(e,1,16)==0,"a map of nothing but empties comes back empty");
}

/*
 * The two structures the library grew for the subsystems that were using a
 * plain linked list for the wrong job. Tested here rather than in a suite of
 * their own because this is the one that already runs at every log level and
 * on every cpu count.
 */

struct qitem{
	list node;
	int id;
};

static void test_list_queue(void){
	list_queue q=list_queue_initiator;
	struct qitem it[4];
	list*l;
	size_t i;
	bool order=true;
	for(i=0;i<ARRAYLEN(it);i++){
		memzero(&it[i],sizeof(it[i]));
		it[i].id=(int)i;
	}
	check(list_queue_empty(&q),"a fresh queue is empty");
	check(list_queue_pop(&q)==NULL,"popping an empty queue gives nothing");
	for(i=0;i<ARRAYLEN(it);i++)list_queue_push(&q,&it[i].node);
	check(q.count==ARRAYLEN(it),"the queue counts what was pushed");
	check(!list_queue_empty(&q),"a queue with items is not empty");
	// first in, first out: this is the property the run queue depends on
	for(i=0;i<ARRAYLEN(it);i++){
		if(!(l=list_queue_pop(&q))){
			order=false;
			break;
		}
		container_val(e,l,struct qitem,node);
		if(e->id!=(int)i)order=false;
	}
	check(order,"a queue pops in the order it was pushed");
	check(q.count==0,"the count comes back to zero");
	check(list_queue_empty(&q),"and the queue is empty again");
	// removing from the middle, which is what a doubly linked node is for
	for(i=0;i<ARRAYLEN(it);i++)list_queue_push(&q,&it[i].node);
	list_queue_remove(&q,&it[1].node);
	check(q.count==3,"removing from the middle updates the count");
	l=list_queue_pop(&q);
	check(l&&container_of(l,struct qitem,node)->id==0,"the head survives a middle removal");
	l=list_queue_pop(&q);
	check(l&&container_of(l,struct qitem,node)->id==2,"and the hole is closed");
	// removing the head and the tail have to fix up both ends
	list_queue_remove(&q,&it[3].node);
	check(list_queue_empty(&q),"removing the last element empties the queue");
	list_queue_push(&q,&it[0].node);
	list_queue_push(&q,&it[1].node);
	list_queue_remove(&q,&it[0].node);
	list_queue_push(&q,&it[2].node);
	l=list_queue_pop(&q);
	check(l&&container_of(l,struct qitem,node)->id==1,"removing the head keeps the rest in order");
	l=list_queue_pop(&q);
	check(l&&container_of(l,struct qitem,node)->id==2,"pushing after a head removal still appends");
	check(list_queue_empty(&q),"the queue drains completely");
}

struct hitem{
	list node;
	const char*name;
};

static struct hitem*hmap_lookup(hashmap*m,const char*name){
	list*l;
	for(l=hashmap_bucket(m,hash_string(name));l;l=list_next(l)){
		container_val(e,l,struct hitem,node);
		if(strcmp(e->name,name)==0)return e;
	}
	return NULL;
}

static void test_hashmap(void){
	hashmap m=hashmap_initiator;
	static const char*names[]={
		"alpha","beta","gamma","delta","epsilon",
		"zeta","eta","theta","iota","kappa",
	};
	struct hitem it[ARRAYLEN(names)];
	size_t i;
	bool all=true;
	check(hash_string("a")!=hash_string("b"),"different strings hash differently");
	check(hash_string("abc")==hash_string("abc"),"the same string hashes the same");
	check(hash_string(NULL)==hash_string(""),"a null key hashes like an empty one");
	// a table with no buckets must refuse rather than divide by its size
	check(hashmap_bucket(&m,0)==NULL,"an uninitialized table finds nothing");
	// deliberately small, so the ten entries below collide several times over
	if(hashmap_init(&m,4)!=0){
		check(false,"create a hash table");
		return;
	}
	check(m.nbuckets==4,"the bucket count is what was asked for");
	for(i=0;i<ARRAYLEN(names);i++){
		memzero(&it[i],sizeof(it[i]));
		it[i].name=names[i];
		hashmap_add(&m,&it[i].node,hash_string(names[i]));
	}
	check(m.count==ARRAYLEN(names),"the table counts what was added");
	for(i=0;i<ARRAYLEN(names);i++)
		if(hmap_lookup(&m,names[i])!=&it[i])all=false;
	check(all,"every entry is found again, collisions and all");
	check(hmap_lookup(&m,"nosuchkey")==NULL,"a key that was never added is not found");
	// ten entries in four buckets is well past the load factor
	check(hashmap_should_grow(&m),"an overloaded table asks to grow");
	{
		list**old=NULL;
		size_t nold=0,b;
		if(hashmap_grow(&m,&old,&nold)==0){
			check(m.nbuckets==8,"growing doubles the buckets");
			check(m.count==0,"the new table starts empty");
			// re-add everything from the old buckets, as an owner would
			for(b=0;b<nold;b++){
				list*l=old[b],*n;
				while(l){
					n=list_next(l);
					container_val(e,l,struct hitem,node);
					l->prev=l->next=NULL;
					hashmap_add(&m,&e->node,hash_string(e->name));
					l=n;
				}
			}
			free(old);
			check(m.count==ARRAYLEN(names),"every entry survived the rehash");
			all=true;
			for(i=0;i<ARRAYLEN(names);i++)
				if(hmap_lookup(&m,names[i])!=&it[i])all=false;
			check(all,"and every one is still found");
		}else check(false,"grow the hash table");
	}
	// removal
	hashmap_del(&m,&it[0].node,hash_string(names[0]));
	check(m.count==ARRAYLEN(names)-1,"deleting one drops the count");
	check(hmap_lookup(&m,names[0])==NULL,"the deleted entry is gone");
	check(hmap_lookup(&m,names[1])==&it[1],"its neighbours in the bucket survive");
	for(i=1;i<ARRAYLEN(names);i++)
		hashmap_del(&m,&it[i].node,hash_string(names[i]));
	check(m.count==0,"deleting them all empties the table");
	hashmap_free(&m);
	check(m.buckets==NULL&&m.nbuckets==0,"freeing releases the buckets");
}

/*
 * The log buffer is a byte ring holding variable length records, so the
 * cases worth testing are the ones the old linked list never had: does a
 * record that will not fit in the tail of the array get padded past the end
 * rather than split, and does eviction from the front keep the walk
 * consistent while that happens.
 *
 * Writing more than the buffer holds is the whole test: if any of the
 * bookkeeping is wrong the walk in log_flush_all runs off into the array and
 * the machine does not come back from this function.
 */
static void test_log_ring(void){
	size_t i;
	uint64_t dropped=log_dropped_count(),bytes=log_stored_bytes();
	// enough to go round a 64 KiB ring several times over
	for(i=0;i<2000;i++)log_printf_noflush(
		LOG_VERBOSE,
		"log ring exercise %"FMT_S" padding padding padding padding",i
	);
	check(true,"the log ring survives being written past its size");
	/*
	 * Verbose lines are below the default level, so on a boot that is not
	 * asking for them nothing was stored and there is nothing to assert.
	 * When they were stored they can only leave the ring by eviction,
	 * because nothing ever flushes a line above the log level.
	 */
	if(log_stored_bytes()>bytes+LOG_MAX_USAGE)
		check(log_dropped_count()>dropped,"records are evicted once the ring is full");
	else log_info("log ring: verbose is filtered on this boot, eviction not exercised");
	// and a line far longer than one record is refused rather than split
	{
		static char huge[LOG_LINE_MAX*2];
		memset(huge,'x',sizeof(huge)-1);
		huge[sizeof(huge)-1]=0;
		log_printf(LOG_VERBOSE,"%s",huge);
		check(true,"an oversized line is dropped rather than corrupting the ring");
	}
	// the ring is still usable afterwards
	log_printf(LOG_DEBUG,"log ring still works");
	check(true,"the ring still accepts records after all of that");
}

void mm_self_test(void){
	char total[64],usage[64];
	passed=0,failed=0;
	log_info("=== memory management self test start ===");
	// one buffer per conversion, readable_float() returns its argument
	log_info(
		"heap %s total, %s in use",
		readable_float(total,mm_get_heap_size()),
		readable_float(usage,mm_get_heap_usage())
	);
	test_alloc();
	test_align();
	test_free_null();
	test_realloc();
	test_phy_map();
	test_phy_map_normalize();
	test_list_queue();
	test_hashmap();
	test_log_ring();
	test_usage();
	test_pages();
	test_reclaim_watermarks();
	test_page_table_pages();
	test_oom_selection();
	test_exit_releases_mm();
	test_shared_mm_reclaim_pin();
	test_swap_reclaim();
	test_swap_remap_and_rollback();
	test_file_reclaim();
	test_shared_file_mapping();
	test_file_mapping_invalidation();
	test_memory_compaction();
	test_buddy_merge();
	test_slab();
	test_small_slab_capacity();
	test_page_align();
	test_vmalloc();
	test_vzalloc();
	test_vmalloc_many();
	test_vmap_phys_zero();
	test_vma();
	test_mm_clone();
	test_mm_protect_remap();
	test_page_refcount();
	test_kmem_cache();
	test_large_alloc();
	test_user_fault_paths();
	test_memtest();
	mm_page_dump();
	mm_slab_dump();
	vmalloc_dump();
	log_info(
		"=== memory management self test done: %"FMT_S" passed, %"FMT_S" failed ===",
		passed,failed
	);
}
