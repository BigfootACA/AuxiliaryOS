/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "virt-memory-test"
#include<kernel/virt/memory.h>
#include<kernel/mm/page.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<errno.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void invalid_slot(virt_memory*memory,const virt_memory_slot*slot,int expected,const char*description){
	virt_memory_view*before=virt_memory_acquire(memory);
	int result=virt_memory_set_slot(memory,2,slot);
	virt_memory_view*after=virt_memory_acquire(memory);
	check(result==expected&&before==after,description);
	virt_memory_view_unref(before);
	virt_memory_view_unref(after);
}

static void lifetime_test(void){
	virt_memory*memory=virt_memory_create(32);
	mm_pinned_region*backing=mm_pinned_alloc(2);
	virt_memory_view*first=NULL,*second=NULL,*third=NULL;
	uintn_t physical=0,base=backing?mm_pinned_phys(backing):0;
	virt_memory_slot slot={.address=0x100000,.size=2*PAGE_SIZE,.offset=PAGE_SIZE,.access=VIRT_MEMORY_READ,.backing=backing};
	if(!check(memory&&backing,"create an independent memory owner and pinned RAM"))goto done;
	check(!virt_memory_create(31)&&errno==EINVAL,"reject undersized IPA width");
	check(!virt_memory_create(VIRT_MEMORY_MAX_IPA_BITS+1)&&errno==EINVAL,"reject unsupported IPA width");
	check(virt_memory_set_slot(memory,VIRT_MEMORY_SLOT_COUNT,&slot)==EINVAL,"reject out-of-range slot index");
	check(virt_memory_set_slot(memory,0,NULL)==EINVAL,"reject missing slot specification");
	check(virt_memory_remove_slot(memory,0)==ENOENT,"removing an absent slot does not mutate memory");
	check(!virt_memory_set_slot(memory,0,&slot),"publish offset-backed read-only RAM");
	first=virt_memory_acquire(memory);
	check(virt_memory_view_ipa_bits(first)==32&&virt_memory_view_generation(first)==2,"snapshot has its actual address width and generation");
	check(
		!virt_memory_translate(first,slot.address+7,23,VIRT_MEMORY_READ,&physical)&&physical==base+PAGE_SIZE+7,
		"translate exact byte offsets using owned physical backing"
	);
	check(virt_memory_translate(first,slot.address,1,VIRT_MEMORY_WRITE,&physical)==EACCES,"read-only RAM rejects write access");
	check(virt_memory_translate(first,slot.address,1,VIRT_MEMORY_EXECUTE,&physical)==EACCES,"data RAM rejects execute access");
	check(virt_memory_translate(first,slot.address+slot.size-1,2,VIRT_MEMORY_READ,&physical)==EFAULT,"translation cannot cross a slot end");
	check(virt_memory_translate(first,slot.address-1,1,VIRT_MEMORY_READ,&physical)==EFAULT,"translation cannot precede a slot");
	check(virt_memory_translate(first,UINT64_MAX,2,VIRT_MEMORY_READ,&physical)==EFAULT,"reject wrapping guest translations");
	check(virt_memory_translate(first,slot.address,0,VIRT_MEMORY_READ,&physical)==EINVAL,"reject empty translations");
	check(virt_memory_translate(first,slot.address,1,0,&physical)==EINVAL,"require an explicit access mode");
	check(virt_memory_translate(first,slot.address,1,VIRT_MEMORY_READ,NULL)==EINVAL,"reject a missing translation output");
	virt_memory_slot invalid=slot;
	invalid.address+=PAGE_SIZE;
	invalid_slot(memory,&invalid,EEXIST,"reject overlapping distinct slots without replacing the snapshot");
	invalid=slot;
	invalid.address++;
	invalid_slot(memory,&invalid,EINVAL,"reject misaligned IPA without changing the snapshot");
	invalid=slot;
	invalid.offset++;
	invalid_slot(memory,&invalid,EINVAL,"reject misaligned backing offset");
	invalid=slot;
	invalid.size++;
	invalid_slot(memory,&invalid,EINVAL,"reject misaligned length");
	invalid=slot;
	invalid.size=0;
	invalid_slot(memory,&invalid,EINVAL,"reject empty mapped regions");
	invalid=slot;
	invalid.offset=4*PAGE_SIZE;
	invalid_slot(memory,&invalid,EINVAL,"reject backing overrun");
	invalid=slot;
	invalid.offset=SIZE_MAX;
	invalid_slot(memory,&invalid,EINVAL,"reject wrapping backing offsets");
	invalid=slot;
	invalid.address=(UINT64_C(1)<<32)-PAGE_SIZE;
	invalid_slot(memory,&invalid,EINVAL,"reject a slot crossing the IPA limit");
	invalid=slot;
	invalid.address=UINT64_MAX-PAGE_SIZE+1;
	invalid_slot(memory,&invalid,EINVAL,"reject guest address overflow");
	invalid=slot;
	invalid.access=1U<<31;
	invalid_slot(memory,&invalid,EINVAL,"reject unknown permission bits");
	invalid=slot;
	invalid.backing=NULL;
	invalid_slot(memory,&invalid,EINVAL,"physical mappings require a real pinned ownership token");
	slot.offset=0;
	slot.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE|VIRT_MEMORY_EXECUTE;
	check(!virt_memory_set_slot(memory,0,&slot),"replace a slot with a new physical view and rights");
	second=virt_memory_acquire(memory);
	check(!virt_memory_translate(second,slot.address,1,slot.access,&physical)&&physical==base,"replacement resolves to the new backing offset");
	check(
		!virt_memory_translate(first,slot.address,1,VIRT_MEMORY_READ,&physical)&&physical==base+PAGE_SIZE,
		"previous snapshot retains its old physical mapping after replacement"
	);
	check(virt_memory_translate(first,slot.address,1,VIRT_MEMORY_WRITE,&physical)==EACCES,"previous snapshot retains its old rights");
	slot.address=(UINT64_C(1)<<32)-PAGE_SIZE;
	slot.size=PAGE_SIZE;
	check(!virt_memory_set_slot(memory,VIRT_MEMORY_SLOT_COUNT-1,&slot),"highest numbered slot may occupy the final IPA page");
	third=virt_memory_acquire(memory);
	check(
		!virt_memory_translate(third,(UINT64_C(1)<<32)-1,1,VIRT_MEMORY_READ,&physical)&&physical==base+PAGE_SIZE-1,
		"the final IPA byte translates without truncation"
	);
	virt_memory_view_unref(third);
	third=NULL;
	check(!virt_memory_remove_slot(memory,0),"remove an active slot atomically");
	third=virt_memory_acquire(memory);
	check(virt_memory_translate(third,0x100000,1,VIRT_MEMORY_READ,&physical)==EFAULT,"new readers see slot removal");
	virt_memory_view_unref(third);
	third=NULL;
	mm_pinned_unref(backing);
	backing=NULL;
	virt_memory_unref(virt_memory_ref(memory));
	virt_memory_unref(memory);
	memory=NULL;
	check(
		!virt_memory_translate(second,0x100000,1,VIRT_MEMORY_WRITE,&physical)&&physical==base,
		"retained snapshot survives memory-owner and creator-backing destruction"
	);
	check(page_ref_read(phys_to_page(base))>0,"a retained snapshot keeps its physical pages allocated");
done:
	virt_memory_view_unref(third);
	virt_memory_view_unref(second);
	virt_memory_view_unref(first);
	virt_memory_unref(memory);
	mm_pinned_unref(backing);
	if(base)check(phys_to_page(base)->flags&(PAGE_FLAG_FREE|PAGE_FLAG_FREE_TAIL),"final snapshot release returns owned RAM to the allocator");
}

typedef struct memory_worker{
	virt_memory*memory;
	mm_pinned_region*backing;
	bool*start;
	unsigned id;
	unsigned committed;
}memory_worker;

static int update_worker(void*argument){
	memory_worker*worker=argument;
	while(!__atomic_load_n(worker->start,__ATOMIC_ACQUIRE))task_yield();
	virt_memory_slot slot={
		.address=0x200000+worker->id*0x10000,
		.size=PAGE_SIZE,
		.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE,
		.backing=worker->backing,
	};
	for(unsigned iteration=0;iteration<32;iteration++){
		int result=EAGAIN;
		slot.offset=(iteration%2)*PAGE_SIZE;
		for(unsigned retry=0;retry<256&&result==EAGAIN;retry++){
			result=virt_memory_set_slot(worker->memory,worker->id,&slot);
			if(result==EAGAIN)task_yield();
		}
		if(result)return result;
		worker->committed++;
		task_yield();
	}
	return 0;
}

static void concurrent_test(void){
	virt_memory*memory=virt_memory_create(32);
	mm_pinned_region*backing=mm_pinned_alloc(1);
	virt_memory_view*initial=NULL,*final=NULL;
	task*children[2]={0};
	bool start=false;
	memory_worker workers[2]={
		{.memory=memory,.backing=backing,.start=&start,.id=0},
		{.memory=memory,.backing=backing,.start=&start,.id=1},
	};
	if(!check(memory&&backing,"prepare concurrent slot writers"))goto done;
	initial=virt_memory_acquire(memory);
	for(unsigned i=0;i<ARRAY_SIZE(children);i++){
		children[i]=task_create_kernel_ex("virt-slot-writer",update_worker,&workers[i],TASK_PRIORITY_DEFAULT,false);
		if(children[i]&&task_start(children[i]))task_free(children[i]),children[i]=NULL;
		check(children[i]!=NULL,"start an independent concurrent slot writer");
	}
	__atomic_store_n(&start,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<ARRAY_SIZE(children);i++)if(children[i]){
		int result=-1;
		check(!task_join(children[i],&result)&&!result&&workers[i].committed==32,"concurrent writer completes and joins");
	}
	final=virt_memory_acquire(memory);
	check(
		virt_memory_view_generation(final)==1+workers[0].committed+workers[1].committed,
		"publication generation accounts for every committed update without lost writes"
	);
	for(unsigned i=0;i<ARRAY_SIZE(children);i++)if(children[i]){
		virt_memory_slot slot;
		check(!virt_memory_view_slot(final,i,&slot)&&slot.offset==PAGE_SIZE,"both final slots survive competing publication");
		check(virt_memory_view_slot(initial,i,&slot)==ENOENT,"retained readers never observe partial or later publications");
	}
done:
	virt_memory_view_unref(final);
	virt_memory_view_unref(initial);
	mm_pinned_unref(backing);
	virt_memory_unref(memory);
}

static void preparation_test(void){
	virt_memory*memory=virt_memory_create(32);
	mm_pinned_region*backing=mm_pinned_alloc(0);
	virt_memory_view*old=NULL,*next=NULL,*removed=NULL,*current=NULL;
	uintn_t physical=0;
	if(!check(memory&&backing,"prepare independently publishable memory snapshots"))goto done;
	old=virt_memory_acquire(memory);
	virt_memory_slot slot={.address=0x100000,.size=PAGE_SIZE,.access=VIRT_MEMORY_READ,.backing=backing};
	next=virt_memory_view_replace(old,0,&slot);
	if(!check(next!=NULL,"prepare a slot before any engine or reader observes it"))goto done;
	current=virt_memory_acquire(memory);
	check(current==old&&virt_memory_view_generation(next)==2,"preparing a candidate never publishes it to the memory owner");
	check(
		!virt_memory_translate(next,slot.address,1,VIRT_MEMORY_READ,&physical)&&physical==mm_pinned_phys(backing),
		"prepared view retains its own complete pinned translation"
	);
	check(virt_memory_translate(old,slot.address,1,VIRT_MEMORY_READ,&physical)==EFAULT,"old readers remain isolated from the candidate");
	removed=virt_memory_view_replace(next,0,NULL);
	check(removed&&virt_memory_view_generation(removed)==3,"slot removal can also be prepared before hardware publication");
	check(virt_memory_translate(removed,slot.address,1,VIRT_MEMORY_READ,&physical)==EFAULT,"prepared removal has no residual translation");
	check(!virt_memory_translate(next,slot.address,1,VIRT_MEMORY_READ,&physical),"removal preparation preserves the previous candidate");
done:
	virt_memory_view_unref(current);
	virt_memory_view_unref(removed);
	virt_memory_view_unref(next);
	virt_memory_view_unref(old);
	virt_memory_unref(memory);
	mm_pinned_unref(backing);
}

static void resize_test(void){
	virt_memory*memory=virt_memory_create(32);
	mm_pinned_region*backing=mm_pinned_alloc(0);
	virt_memory_view*old=NULL,*grown=NULL,*mapped=NULL,*removed=NULL,*shrunk=NULL;
	if(!check(memory&&backing,"prepare dynamically sized internal memory snapshots"))goto done;
	old=virt_memory_acquire(memory);
	unsigned slots=VIRT_MEMORY_SLOT_COUNT+17;
	grown=virt_memory_view_resize(old,slots);
	if(!check(grown&&virt_memory_view_slot_count(grown)==slots,"grow a private view beyond the default KVM slot count"))goto done;
	check(virt_memory_view_slot_count(old)==VIRT_MEMORY_SLOT_COUNT,"growth never changes the original snapshot or published ABI size");
	virt_memory_slot slot={.address=0x800000,.size=PAGE_SIZE,.access=VIRT_MEMORY_READ,.backing=backing};
	mapped=virt_memory_view_replace(grown,slots-1,&slot);
	if(!check(mapped!=NULL,"install real backing in a dynamically added slot"))goto done;
	uintn_t physical=0;
	check(
		!virt_memory_translate(mapped,slot.address,1,VIRT_MEMORY_READ,&physical)&&physical==mm_pinned_phys(backing),
		"translation traverses high numbered slots and retains exact backing"
	);
	check(virt_memory_translate(mapped,slot.address,1,VIRT_MEMORY_WRITE,&physical)==EACCES,"high slots preserve read-only permissions");
	check(virt_memory_translate(grown,slot.address,1,VIRT_MEMORY_READ,&physical)==EFAULT,"adding a high slot preserves old readers");
	check(!virt_memory_view_resize(mapped,VIRT_MEMORY_SLOT_COUNT)&&errno==EBUSY,"shrinking cannot silently drop a live high slot");
	check(!virt_memory_view_resize(mapped,0)&&errno==EINVAL,"reject an empty snapshot capacity");
	removed=virt_memory_view_replace(mapped,slots-1,NULL);
	shrunk=virt_memory_view_resize(removed,VIRT_MEMORY_SLOT_COUNT);
	check(shrunk&&virt_memory_view_slot_count(shrunk)==VIRT_MEMORY_SLOT_COUNT,"shrink empty tail slots without losing memory ownership");
	check(!virt_memory_translate(mapped,slot.address,1,VIRT_MEMORY_READ,&physical),"shrink/removal cannot release a retained reader's RAM");
done:
	virt_memory_view_unref(shrunk);
	virt_memory_view_unref(removed);
	virt_memory_view_unref(mapped);
	virt_memory_view_unref(grown);
	virt_memory_view_unref(old);
	mm_pinned_unref(backing);
	virt_memory_unref(memory);
}

static int memory_selftest(void){
	passed=failed=0;
	lifetime_test();
	concurrent_test();
	preparation_test();
	resize_test();
	log_info("virt memory self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_memory,"virt-memory","independent VM pinned memory snapshots",memory_selftest,SELFTEST_DEFAULT);
