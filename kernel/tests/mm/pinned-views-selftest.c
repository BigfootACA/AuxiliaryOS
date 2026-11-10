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

static vm_area*index_area(mm_struct*mm,uintn_t address){
	avl_node*node=mm->area_index.node;

	while(node){
		vm_area*area=container_of(node,vm_area,index);

		if(address<area->start)node=node->left;
		else if(address>=area->end)node=node->right;
		else return area;
	}
	return NULL;
}

static bool check_lookups(mm_struct*mm){
	bool valid=true;

	for(list*l=list_first(mm->areas);l;l=list_next(l)){
		vm_area*area=container_of(l,vm_area,node);

		for(uintn_t address=area->start;address<area->end;address+=PAGE_SIZE){
			vm_area*found=mm_find_area_locked(mm,address);
			vm_area*indexed=index_area(mm,address);

			if(found!=indexed){
				log_error("lookup mismatch %llx %p/%p %p [%llx,%llx)",
					(unsigned long long)address,found,indexed,area,
					(unsigned long long)area->start,
					(unsigned long long)area->end);
				valid=false;
			}
		}
		vm_area*end_found=mm_find_area_locked(mm,area->end);
		vm_area*end_indexed=index_area(mm,area->end);

		if(end_found!=end_indexed){
			log_error("exclusive end mismatch %llx %p/%p area=%p [%llx,%llx)",
				(unsigned long long)area->end,end_found,end_indexed,area,
				(unsigned long long)area->start,
				(unsigned long long)area->end);
			valid=false;
		}
	}
	return valid;
}

static unsigned int valid_index(avl_node*node,avl_node*parent,list**cursor,
				list**previous_node,bool*valid,unsigned int depth){
	if(!node)return 0;
	if(depth>32){*valid=false;return 0;}
	vm_area*area=container_of(node,vm_area,index);
	unsigned int left=valid_index(node->left,node,cursor,previous_node,
		valid,depth+1);

	if(node->parent!=parent){
		log_error("index parent mismatch area=%p parent=%p expected=%p",
			area,node->parent,parent);
		*valid=false;
	}
	if(*cursor!=&area->node){
		log_error("index/list order mismatch area=%p cursor=%p list_node=%p",
			area,*cursor,&area->node);
		*valid=false;
	}
	if(area->start>=area->end){
		log_error("invalid area range area=%p [%llx,%llx)",area,
			(unsigned long long)area->start,(unsigned long long)area->end);
		*valid=false;
	}
	if(*cursor){
		if(*previous_node){
			vm_area*previous=container_of(*previous_node,vm_area,node);
			if(previous->end>area->start){
				log_error("VMA overlap %p [%llx,%llx) %p [%llx,%llx)",previous,
					(unsigned long long)previous->start,
					(unsigned long long)previous->end,area,
					(unsigned long long)area->start,
					(unsigned long long)area->end);
				*valid=false;
			}
		}
		*previous_node=*cursor;
		*cursor=list_next(*cursor);
	}
	unsigned int right=valid_index(node->right,node,cursor,previous_node,
		valid,depth+1);
	unsigned int height=1+MAX(left,right);

	if(left>right+1||right>left+1){
		log_error("index imbalance area=%p left=%u right=%u",area,left,right);
		*valid=false;
	}
	if(node->height!=height){
		log_error("index height mismatch area=%p stored=%u computed=%u left=%u right=%u",
			area,node->height,height,left,right);
		*valid=false;
	}
	return height;
}

static bool check_indexed(mm_struct*mm){
	bool valid=true;
	list*cursor=list_first(mm->areas);
	list*previous_node=NULL;

	(void)valid_index(mm->area_index.node,NULL,&cursor,&previous_node,&valid,0);
	if(cursor){
		log_error("index walk left unconsumed list node %p",cursor);
		valid=false;
	}
	return valid;
}

static void dump_tree(avl_node*node,unsigned int depth){
	if(!node)return;
	if(depth>32){
		log_error("index walk stopped at depth %u node=%p",depth,node);
		return;
	}
	vm_area*area=container_of(node,vm_area,index);

	dump_tree(node->left,depth+1);
	log_error("index depth=%u area=%p range=[%llx,%llx) parent=%p height=%u",
		depth,area,(unsigned long long)area->start,
		(unsigned long long)area->end,node->parent,node->height);
	dump_tree(node->right,depth+1);
}

static void dump_index(mm_struct*mm,uintn_t start,uintn_t end,
		       unsigned int round,unsigned int iteration,unsigned int page,
		       unsigned int view_index){
	unsigned int count=0;

	log_error("index failure r=%u i=%u page=%u view=%u mm=%p id=%llu [%llx,%llx)",
		round,iteration,page,view_index,mm,(unsigned long long)mm->id,
		(unsigned long long)start,(unsigned long long)end);
	for(list*l=list_first(mm->areas);l&&count<128;l=list_next(l)){
		vm_area*area=container_of(l,vm_area,node);

		log_error("area[%u] %p range=[%llx,%llx) prot=%x index=%p height=%u",
			count++,area,(unsigned long long)area->start,
			(unsigned long long)area->end,area->prot,&area->index,
			area->index.height);
	}
	if(count==128)log_error("area list dump stopped after %u entries",count);
	log_error("index root=%p lookup0=%p lookup1=%p",mm->area_index.node,
		mm->lookup_areas[0],mm->lookup_areas[1]);
	dump_tree(mm->area_index.node,0);
}

static bool check_index_state(mm_struct*mm,uintn_t start,uintn_t end,
			      unsigned int iteration,unsigned int page){
	bool indexed,cold=true;

	spinlock_lock(&mm->lock);
	indexed=check_indexed(mm);
	if(indexed){
		indexed&=check_lookups(mm);
		memzero(mm->lookup_areas,sizeof(mm->lookup_areas));
		for(list*l=list_first(mm->areas);l;l=list_next(l)){
			vm_area*area=container_of(l,vm_area,node);
			bool first=mm_find_area_locked(mm,area->start)==area;
			bool last=mm_find_area_locked(mm,area->end-1)==area;

			if(!first||!last){
				log_error("cold lookup mismatch %p [%llx,%llx) %d/%d",
					area,(unsigned long long)area->start,
					(unsigned long long)area->end,first,last);
				cold=false;
			}
		}
	}else cold=false;
	if(!indexed||!cold)dump_index(mm,start,end,0,iteration,page,0);
	spinlock_unlock(&mm->lock);
	return indexed&&cold;
}

typedef struct view_worker{
	mm_pinned_view views[2];
	completion*start;
}view_worker;

static int change_worker(void*context){
	view_worker*worker=context;
	int error=selftest_wait_completion(worker->start);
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

static void fragmented_test(void){
	mm_struct*mm=mm_new();
	mm_pinned_region*memory=mm_pinned_alloc(5);

	if(!check(mm&&memory,"create fragmented view fixture"))
		goto done;
	uintn_t base=VIRT_USER_MMAP_BASE;
	mm_pinned_view view={
		.mm=mm,.address=base,.size=32*PAGE_SIZE,.memory=memory,
		.prot=VM_READ|VM_WRITE,
	};
	unsigned int pages[]={13,7,1,27,21,15,9,3,29,23,17,11};

	if(!check(!mm_pinned_views_apply(&view,1,MM_PINNED_VIEWS_MAP),
		  "map fragmented view fixture"))
		goto done;
	for(unsigned int i=0;i<ARRAY_SIZE(pages);i++){
		unsigned int page=pages[i];

		view.address=base+page*PAGE_SIZE;
		view.size=PAGE_SIZE;
		view.prot=VM_READ;
		int error=mm_pinned_views_apply(&view,1,MM_PINNED_VIEWS_PROTECT);

		if(error){
			spinlock_lock(&mm->lock);
			dump_index(mm,view.address,view.address+view.size,0,i,page,0);
			spinlock_unlock(&mm->lock);
		}
		if(!check(!error,"split fragmented view boundaries"))goto done;
		if(!check(check_index_state(mm,view.address,view.address+view.size,
					   i,page),"indexed lookups retain every split VMA"))
			goto done;
	}
	view.address=base;
	view.size=32*PAGE_SIZE;
	view.prot=VM_READ|VM_WRITE;
	int error=mm_pinned_views_apply(&view,1,MM_PINNED_VIEWS_PROTECT);

	if(!check(!error,"merge the split pinned view before head trimming"))goto done;
	if(!check(check_index_state(mm,base,base+view.size,ARRAY_SIZE(pages),0),
		   "coalesced VMA remains indexed"))goto done;
	mm_pinned_view trimmed={
		.mm=mm,.address=base,.size=PAGE_SIZE,
	};
	error=mm_pinned_views_apply(&trimmed,1,MM_PINNED_VIEWS_UNMAP);
	if(!check(!error,"trim a pinned VMA from its head"))goto done;
	if(!check(check_index_state(mm,base+PAGE_SIZE,base+view.size,
				    ARRAY_SIZE(pages)+1,0),
		   "head-trimmed VMA remains indexed"))goto done;
	trimmed.memory=memory;
	trimmed.prot=VM_READ|VM_WRITE;
	error=mm_pinned_views_apply(&trimmed,1,MM_PINNED_VIEWS_MAP);
	if(!check(!error,"restore the trimmed pinned page"))goto done;
	if(!check(check_index_state(mm,base,base+view.size,
				    ARRAY_SIZE(pages)+2,0),
		   "restored pinned VMA remains indexed"))goto done;
done:
	mm_unref(mm);
	mm_pinned_unref(memory);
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
	fragmented_test();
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
