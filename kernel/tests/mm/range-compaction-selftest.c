/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "range-compaction-test"
#include<kernel/mm/page-range.h>
#include<kernel/mm/pinned-range.h>
#include<kernel/mm/page.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/memory.h>
#include<kernel/task/handoff.h>
#include<kernel/time/timer.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<mmu.h>
#include<errno.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static mm_page_range_request exact(uintn_t physical,size_t pages){
	return (mm_page_range_request){
		.pages=pages,
		.minimum=physical,
		.maximum=physical+pages*PAGE_SIZE-1,
		.alignment_pages=1,
		.policy=MM_PAGE_RANGE_EXACT,
	};
}

typedef struct owner_fixture{
	wait_queue wait;
	spinlock lock;
	bool stop;
}owner_fixture;

static int owner_worker(void*data){
	owner_fixture*fixture=data;
	uintn_t flags=spinlock_lock_irqsave(&fixture->lock);
	while(!fixture->stop)(void)sched_handoff_wait(&fixture->wait,&fixture->lock,&flags,0);
	spinlock_unlock_irqrestore(&fixture->lock,flags);
	return 0;
}

static void movable_test(bool compact_any){
	owner_fixture fixture={.wait=wait_queue_initiator("range-owner"),.lock=spinlock_initiator};
	mm_struct*mm=mm_new();
	task*worker=NULL;
	mm_pinned_region*region=NULL;
	const uintn_t address=VIRT_USER_MMAP_BASE;
	const uint64_t marker=UINT64_C(0x12345678abcdef90);
	uint64_t value=0;
	bool started=false;
	if(!check(mm!=NULL,"create an independent address space for a movable executable user page"))goto done;
	if(!check(!mm_map_area(mm,address,PAGE_SIZE,VM_READ|VM_WRITE|VM_EXEC,0,NULL,0)&&
		!mm_copy_to_user(mm,address,&marker,sizeof(marker)),"populate a private user page with real contents and executable permissions"))goto done;
	uint8_t level=0;
	table_desc*pte=mmu_lookup_map_in(mm->root,address,&level);
	if(!check(pte&&pte->valid&&level==MMU_LAST_LEVEL,"resolve the original physical backing of the private mapping"))goto done;
	uintn_t original=ADDR_FROM_PAGE(pte->page);
	mm_page_range_request request={
		.pages=1,
		.minimum=original,
		.maximum=original+PAGE_SIZE-1,
		.alignment_pages=1,
		.policy=compact_any?MM_PAGE_RANGE_FIRST:MM_PAGE_RANGE_EXACT,
	};
	check(!mm_page_range_alloc(&request),"the ordinary range allocator never acquires another owner's live page");
	worker=task_create_kernel_ex("range-owner",owner_worker,&fixture,TASK_PRIORITY_DEFAULT,false);
	if(!check(worker!=NULL,"create a real task retaining the address-space owner"))goto done;
	worker->mm=mm_ref(mm);
	if(!check(!task_start(worker),"start the independent mapping owner"))goto done;
	started=true;
	bool idle=false;
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit: if(!idle)task_msleep(1);",__FILE__,__LINE__);
		do{
			sched_lock_acquire();
			idle=worker->state==TASK_SLEEP&&!worker->oncpu;
			sched_lock_release();
			if(!idle)task_msleep(1);
		}while(((!idle) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	if(!check(idle,"the owner reaches an actual stopped-MM migration boundary"))goto done;
	region=compact_any?mm_pinned_alloc_range_compact_any(&request):
		mm_pinned_alloc_range_compact(&request);
	if(!check(region&&mm_pinned_phys(region)==original,
		compact_any?
		"FIRST compaction acquires the former physical page without stealing its old mapping":
		"EXACT compaction acquires the former physical page without stealing its old mapping"))goto done;
	pte=mmu_lookup_map_in(mm->root,address,&level);
	check(pte&&pte->valid&&ADDR_FROM_PAGE(pte->page)!=original,"the owner's unchanged virtual address now refers to different physical backing");
	check(!mm_copy_from_user(mm,&value,address,sizeof(value))&&value==marker,"user contents survive the physical migration");
	value=0;
	check(!mm_copy_from_executable(mm,&value,address,sizeof(value))&&value==marker,"the migrated mapping retains executable access");
	check(*(uint64_t*)mm_pinned_data(region)==0,"new pinned ownership zeroes the acquired page after preserving the original owner");
	*(uint64_t*)mm_pinned_data(region)=~marker;
	check(!mm_copy_from_user(mm,&value,address,sizeof(value))&&value==marker,"writes through the new physical owner cannot change the relocated user's bytes");
	mm_pinned_unref(region);
	region=NULL;
	check(!mm_copy_from_user(mm,&value,address,sizeof(value))&&value==marker,"releasing the new allocation preserves the relocated mapping and its lifetime");
done:
	mm_pinned_unref(region);
	if(worker){
		uintn_t flags=spinlock_lock_irqsave(&fixture.lock);
		fixture.stop=true;
		(void)wait_queue_wake_all(&fixture.wait);
		spinlock_unlock_irqrestore(&fixture.lock,flags);
		if(started){
			int code=-1;
			check(!task_join(worker,&code)&&!code,"the original mapping owner resumes and exits after range migration");
		}else task_free(worker);
	}
	mm_unref(mm);
}

static void rejection_tests(void){
	page*kernel=alloc_page();
	if(check(kernel!=NULL,"allocate an ordinary kernel page for isolation rejection")){
		uint64_t*bytes=page_to_virt(kernel);
		bytes[0]=UINT64_C(0x9876543210abcdef);
		mm_page_range_request request=exact(page_to_phys(kernel),1);
		check(!mm_pinned_alloc_range_compact(&request),"explicit compaction never steals a live kernel allocation");
		check(bytes[0]==UINT64_C(0x9876543210abcdef),"rejected kernel acquisition leaves its actual bytes intact");
		free_page(kernel);
	}
	mm_pinned_region*pinned=mm_pinned_alloc(0);
	if(check(pinned!=NULL,"allocate a stable pinned backing")){
		mm_page_range_request request=exact(mm_pinned_phys(pinned),1);
		check(!mm_pinned_alloc_range_compact(&request),"explicit compaction preserves an existing pinned physical address");
		mm_pinned_unref(pinned);
	}
	mm_page_range_request request={.policy=MM_PAGE_RANGE_FIRST};
	check(!mm_page_range_alloc_compact(&request)&&errno==EINVAL,"compacting acquisition requires the explicit exact-address policy");
	check(!mm_page_range_alloc_compact(NULL)&&errno==EINVAL,"compacting acquisition rejects a missing request");
}

typedef struct delayed_free{
	page*page;
	uint64_t delay_ms;
}delayed_free;

static int delayed_free_worker(void*data){
	delayed_free*job=data;
	task_msleep(job->delay_ms);
	free_page(job->page);
	return 0;
}

static void transient_test(void){
	page*kernel=alloc_page();
	if(!check(kernel!=NULL,"allocate a short-lived kernel page inside the requested interval"))return;
	uintn_t physical=page_to_phys(kernel);
	delayed_free job={.page=kernel,.delay_ms=MM_COMPACT_EXACT_WAIT_MS/4U};
	task*worker=task_create_kernel_ex("range-transient",delayed_free_worker,&job,TASK_PRIORITY_DEFAULT,false);
	if(!check(worker!=NULL,"create the task that frees the short-lived page")){
		free_page(kernel);
		return;
	}
	if(!check(!task_start(worker),"start the task that frees the short-lived page")){
		task_free(worker);
		free_page(kernel);
		return;
	}
	mm_page_range_request request=exact(physical,1);
	mm_pinned_region*region=mm_pinned_alloc_range_compact(&request);
	check(region&&mm_pinned_phys(region)==physical,
		"explicit compaction waits for a kernel page freed shortly after and takes its exact address");
	int code=-1;
	check(!task_join(worker,&code)&&!code,"the short-lived page owner exits after freeing it");
	mm_pinned_unref(region);
}

static void arbitrary_test(void){
	page*block=alloc_pages(4);
	if(!check(block!=NULL,"allocate a bounded physical interval for non-power-of-two acquisition"))return;
	uintn_t physical=page_to_phys(block)+3*PAGE_SIZE;
	free_pages(block,4);
	mm_page_range_request request=exact(physical,7);
	if(check(mm_page_compact_range_candidate(physical/PAGE_SIZE,7),"isolate an unaligned seven-page physical interval")){
		check(!mm_page_range_alloc(&request),"ordinary range claims exclude an active compaction interval");
		mm_page_compact_abort();
	}
	mm_pinned_region*region=mm_pinned_alloc_range_compact(&request);
	check(region&&mm_pinned_phys(region)==physical&&mm_pinned_size(region)==7*PAGE_SIZE,
		"explicit compaction supports the exact byte bounds and size of an arbitrary page count");
	mm_pinned_unref(region);
}

static void compact_any_bounds_test(void){
	mm_pinned_region*regions[128]={0},*range=NULL;
	size_t count=0,guard_index=SIZE_MAX,outside_index=SIZE_MAX;
	uintn_t guard_phys=0,outside_phys=0;
	for(;count<ARRAYLEN(regions);count++){
		regions[count]=mm_pinned_alloc(4);
		if(!regions[count])break;
		uintn_t physical=mm_pinned_phys(regions[count]);
		for(size_t j=0;j<count;j++){
			uintn_t previous=mm_pinned_phys(regions[j]);
			if(previous+16*PAGE_SIZE==physical)
				guard_index=j,outside_index=count;
			else if(physical+16*PAGE_SIZE==previous)
				guard_index=count,outside_index=j;
			if(guard_index!=SIZE_MAX)break;
		}
		if(guard_index!=SIZE_MAX){
			count++;
			break;
		}
	}
	if(!check(guard_index!=SIZE_MAX,"allocate adjacent pinned and free order-4 windows"))goto done;
	guard_phys=mm_pinned_phys(regions[guard_index]);
	outside_phys=mm_pinned_phys(regions[outside_index]);
	mm_pinned_unref(regions[outside_index]);
	regions[outside_index]=NULL;
	check(outside_phys>guard_phys&&outside_phys<(mem_map_end_pfn<<PAGE_SIZE_BITS),
		"keep the out-of-bounds probe below the managed RAM end");
	mm_page_range_request request={
		.pages=1,
		.minimum=outside_phys-2*PAGE_SIZE,
		.maximum=outside_phys-PAGE_SIZE-1,
		.alignment_pages=16,
		.policy=MM_PAGE_RANGE_FIRST,
	};
	range=mm_pinned_alloc_range_compact_any(&request);
	check(!range&&errno==ENOMEM,
		"reject a request whose aligned start rounds beyond its maximum");
	mm_pinned_unref(range);
	range=NULL;
	request.minimum=guard_phys;
	request.maximum=guard_phys+PAGE_SIZE-1;
	range=mm_pinned_alloc_range_compact_any(&request);
	check(!range&&errno==ENOMEM,
		"stop after a failed window advances beyond the request maximum");
	mm_pinned_unref(range);
	range=NULL;
done:
	for(size_t i=0;i<count;i++)mm_pinned_unref(regions[i]);
}

static int selftest(void){
	passed=failed=0;
	movable_test(false);
	movable_test(true);
	rejection_tests();
	transient_test();
	arbitrary_test();
	compact_any_bounds_test();
	log_info("range compaction self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(range_compaction,"range-compaction","exact physical allocation with preserved private user mappings",selftest,SELFTEST_DEFAULT);
