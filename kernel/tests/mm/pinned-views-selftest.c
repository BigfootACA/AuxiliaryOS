/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "pinned-views-test"
#include<kernel/mm/pinned-views.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/page.h>
#include<kernel/mm/notifier.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<errno.h>

#ifdef CONFIG_MM_SELFTEST
extern bool mm_pinned_views_test_lock_order(const mm_pinned_view *views, size_t count);
#endif

static unsigned passed,failed;

typedef struct view_observer{
	unsigned starts;
	unsigned ends;
	bool reject;
}view_observer;

static bool check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
	return success;
}

static int observer_start(mm_notifier*subscription,const mm_invalidation*range){
	(void)range;
	view_observer*observer=subscription->private;
	observer->starts++;
	return observer->reject?EBUSY:0;
}

static void observer_end(mm_notifier*subscription,const mm_invalidation*range){
	(void)range;
	view_observer*observer=subscription->private;
	observer->ends++;
}

static const mm_notifier_ops observer_ops={.start=observer_start,.end=observer_end};

static bool rights(mm_struct*mm,uintn_t address,size_t size,uint32_t expected){
	uint32_t prot=UINT32_MAX;
	return !mm_get_pinned_protection(mm,address,size,&prot)&&prot==expected;
}

typedef struct view_worker{
	mm_pinned_view views[2];
	completion*start;
}view_worker;

static int change_worker(void*context){
	view_worker*worker=context;
	int error=wait_for_completion_timeout(worker->start,3000);
	if(error)return error;
	for(unsigned round=0;round<32;round++){
		for(unsigned i=0;i<ARRAY_SIZE(worker->views);i++)worker->views[i].prot=VM_READ|((round+i)&1U?VM_WRITE:0);
		error=mm_pinned_views_apply(worker->views,ARRAY_SIZE(worker->views),MM_PINNED_VIEWS_PROTECT);
		if(error)return error;
	}
	return 0;
}

static void concurrent_test(mm_struct*a,mm_struct*b,uintn_t base,uintn_t alias){
	completion start;
	completion_init(&start,"pinned-views-start");
	view_worker workers[2]={
		{.views={{.mm=a,.address=base,.size=4*PAGE_SIZE},{.mm=b,.address=alias,.size=4*PAGE_SIZE}},.start=&start},
		{.views={{.mm=b,.address=alias,.size=4*PAGE_SIZE},{.mm=a,.address=base,.size=4*PAGE_SIZE}},.start=&start},
	};
	task*threads[2]={0};
	bool started[2]={0};
	for(unsigned i=0;i<ARRAY_SIZE(threads);i++){
		threads[i]=task_create_kernel_ex("pinned-views",change_worker,workers+i,TASK_PRIORITY_DEFAULT,false);
		started[i]=threads[i]&&!task_start(threads[i]);
		check(started[i],"start opposing-order multi-MM permission workers");
	}
	complete_all(&start);
	for(unsigned i=0;i<ARRAY_SIZE(threads);i++){
		int code=-1;
		if(started[i])check(!task_join(threads[i],&code)&&!code,"opposite request orders share one MM lock order and complete");
		else if(threads[i])task_free(threads[i]);
	}
}

static void transaction_tests(mm_struct*a,mm_struct*b,mm_pinned_region*memory,view_observer*oa,view_observer*ob){
	uintn_t base=mm_pinned_phys(memory),alias=base+16*PAGE_SIZE;
	mm_pinned_view views[]={
		{.mm=a,.address=base,.size=4*PAGE_SIZE,.memory=memory,.prot=VM_READ|VM_WRITE},
		{.mm=b,.address=alias,.size=4*PAGE_SIZE,.memory=memory,.prot=VM_READ},
	};
	if(!check(!mm_pinned_views_apply(views,ARRAY_SIZE(views),MM_PINNED_VIEWS_MAP),"publish two different views of the same actual backing"))return;
	uint32_t value=0x12345678,readback=0;
	check(
		!mm_copy_to_user(a,base,&value,sizeof(value))&&!mm_copy_from_user(b,&readback,alias,sizeof(readback))&&readback==value,
		"writable and readonly views alias one physical object without copying"
	);
	check(mm_copy_to_user(b,alias,&value,sizeof(value))==EFAULT,"maximum ownership views do not silently change execution-view rights");
	mm_pinned_view conflict[]={views[0],views[1]};
	conflict[0].address=base+32*PAGE_SIZE;
	check(
		mm_pinned_views_apply(conflict,ARRAY_SIZE(conflict),MM_PINNED_VIEWS_MAP)==EEXIST&&
		mm_copy_from_user(a,&readback,conflict[0].address,sizeof(readback))==EFAULT,
		"a later overlapping map prevents publication of the first valid view"
	);
	views[0].address+=PAGE_SIZE,views[1].address+=PAGE_SIZE;
	views[0].size=views[1].size=2*PAGE_SIZE;
	views[0].prot=VM_READ,views[1].prot=VM_READ|VM_WRITE;
	conflict[0]=views[0],conflict[1]=views[1];
	conflict[1].address=alias+64*PAGE_SIZE;
	check(
		mm_pinned_views_apply(conflict,ARRAY_SIZE(conflict),MM_PINNED_VIEWS_PROTECT)==ENOENT&&rights(a,base,4*PAGE_SIZE,VM_READ|VM_WRITE),
		"a missing later protection range leaves the complete first view intact"
	);
	view_observer *later = a->id < b->id ? ob : oa;
	view_observer*earlier=later==oa?ob:oa;
	unsigned starts=earlier->starts,ends=earlier->ends;
	later->reject=true;
	check(
		mm_pinned_views_apply(views,ARRAY_SIZE(views),MM_PINNED_VIEWS_PROTECT)==EBUSY&&
		rights(a,base,4*PAGE_SIZE,VM_READ|VM_WRITE)&&rights(b,alias,4*PAGE_SIZE,VM_READ),
		"a later notifier rejection cannot partially protect either MM"
	);
	check(earlier->starts==starts+1&&earlier->ends==ends+1,"aborted group publication balances the earlier MM notifier");
	later->reject=false;
	check(!mm_pinned_views_apply(views,ARRAY_SIZE(views),MM_PINNED_VIEWS_PROTECT),"commit both independently split permission ranges");
	value=0xabcdef01;
	check(
		mm_copy_to_user(a,base+PAGE_SIZE,&value,sizeof(value))==EFAULT&&
		!mm_copy_to_user(b,alias+PAGE_SIZE,&value,sizeof(value))&&
		!mm_copy_from_user(a,&readback,base+PAGE_SIZE,sizeof(readback))&&readback==value,
		"committed middle rights differ while both views still share the same physical contents"
	);
	check(rights(a,base,PAGE_SIZE,VM_READ|VM_WRITE)&&rights(b,alias,PAGE_SIZE,VM_READ),"boundary splits preserve both outside mappings");
	starts=oa->starts+ob->starts;
	check(
		!mm_pinned_views_apply(views,ARRAY_SIZE(views),MM_PINNED_VIEWS_PROTECT)&&oa->starts+ob->starts==starts,
		"validated group no-ops issue no invalidation notifications"
	);
	concurrent_test(a,b,base,alias);
	mm_pinned_view separated[]={
		{.mm=a,.address=base,.size=PAGE_SIZE,.prot=VM_READ|VM_WRITE|VM_EXEC},
		{.mm=a,.address=base+3*PAGE_SIZE,.size=PAGE_SIZE,.prot=VM_READ|VM_WRITE|VM_EXEC},
		{.mm=b,.address=alias,.size=PAGE_SIZE,.prot=VM_READ|VM_WRITE|VM_EXEC},
	};
	starts=oa->starts;
	ends=oa->ends;
	check(!mm_pinned_views_apply(separated,ARRAY_SIZE(separated),MM_PINNED_VIEWS_PROTECT),"dynamic groups support separate ranges in the same MM");
	check(oa->starts==starts+1&&oa->ends==ends+1,"one union notifier interval covers multiple ranges of the same MM");
	mm_pinned_view uniform[]={
		{.mm=a,.address=base,.size=4*PAGE_SIZE,.prot=VM_READ|VM_WRITE},
		{.mm=b,.address=alias,.size=4*PAGE_SIZE,.prot=VM_READ|VM_WRITE},
	};
	check(!mm_pinned_views_apply(uniform,ARRAY_SIZE(uniform),MM_PINNED_VIEWS_PROTECT),"coalesce both views before removing a strictly interior range");
	later->reject=true;
	check(
		mm_pinned_views_apply(views,ARRAY_SIZE(views),MM_PINNED_VIEWS_UNMAP)==EBUSY&&
		!mm_copy_from_user(a,&readback,base+PAGE_SIZE,sizeof(readback))&&!mm_copy_from_user(b,&readback,alias+PAGE_SIZE,sizeof(readback)),
		"a later unmap rejection preserves populated backing in both MMs"
	);
	later->reject=false;
	check(!mm_pinned_views_apply(views,ARRAY_SIZE(views),MM_PINNED_VIEWS_UNMAP),"atomically remove two middle views with prepared boundary objects");
	check(
		mm_copy_from_user(a,&readback,base+PAGE_SIZE,sizeof(readback))==EFAULT&&
		mm_copy_from_user(b,&readback,alias+PAGE_SIZE,sizeof(readback))==EFAULT,
		"neither MM retains stale access to a removed middle range"
	);
	mm_pinned_view tails[]={
		{.mm=a,.address=base,.size=PAGE_SIZE},
		{.mm=a,.address=base+3*PAGE_SIZE,.size=PAGE_SIZE},
		{.mm=b,.address=alias,.size=PAGE_SIZE},
		{.mm=b,.address=alias+3*PAGE_SIZE,.size=PAGE_SIZE},
	};
	check(
		!mm_pinned_views_apply(tails,ARRAY_SIZE(tails),MM_PINNED_VIEWS_UNMAP)&&!a->areas&&!b->areas,
		"release every surviving boundary without a VMA or backing reference leak"
	);
}

static int views_selftest(void){
	passed=failed=0;
	mm_struct*a=mm_new(),*b=mm_new();
	mm_pinned_region*memory=mm_pinned_alloc(2);
	view_observer oa={0},ob={0};
	mm_notifier na={.ops=&observer_ops,.private=&oa,.start=VIRT_USER_START,.end=VIRT_USER_END};
	mm_notifier nb={.ops=&observer_ops,.private=&ob,.start=VIRT_USER_START,.end=VIRT_USER_END};
	if(check(a&&b&&memory,"create separate source and execution view fixtures")){
		u64 saved_a = a->id, saved_b = b->id;
		mm_pinned_view order[] = {
			{.mm = a, .address = VIRT_USER_START, .size = PAGE_SIZE},
			{.mm = b, .address = VIRT_USER_START, .size = PAGE_SIZE},
		};

		if ((uintn_t)a < (uintn_t)b)
			a->id = UINT64_MAX, b->id = UINT64_MAX - 1;
		else
			a->id = UINT64_MAX - 1, b->id = UINT64_MAX;
#ifdef CONFIG_MM_SELFTEST
		check(mm_pinned_views_test_lock_order(order, ARRAY_SIZE(order)),
		      "multi-MM lock order follows address-space ids");
#endif
		a->id = saved_a, b->id = saved_b;
		if(check(!mm_notifier_register(a,&na)&&!mm_notifier_register(b,&nb),"register real per-MM invalidation observers"))
			transaction_tests(a,b,memory,&oa,&ob);
	}
	mm_notifier_unregister(&nb);
	mm_notifier_unregister(&na);
	mm_unref(b);
	mm_unref(a);
	mm_pinned_unref(memory);
	check(!mm_pinned_views_apply(NULL,0,MM_PINNED_VIEWS_UNMAP),"an empty group succeeds without allocation or mutation");
	log_info("Pinned views self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(pinned_views,"pinned-views","atomic pinned memory views and concurrent MM ordering",views_selftest,SELFTEST_DEFAULT);
