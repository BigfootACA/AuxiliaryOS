/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-map-capture-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<platform.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/mm/inventory.h>
#include<kernel/mm/inventory-capture.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/firmware/efi-domain.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/task/task-api.h>
#include"../../uefi/domain/memory-region.h"

#define CAPTURE_MAP_CAPACITY 4096U

typedef struct capture_fixture{
	efi_domain*domain;
	efi_memory_descriptor*map;
	uintn_t target;
	unsigned attempts;
	efi_status mutation_status;
	int ram_status;
	bool allocated;
}capture_fixture;

static unsigned passed,failed;

typedef struct capture_worker{
	bool ready;
	bool stop;
	uint64_t iterations;
}capture_worker;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static int mutate_while_emitting(const efi_memory_descriptor*descriptor,size_t index,void*data){
	capture_fixture*fixture=data;
	if(!index){
		fixture->attempts++;
		uintn_t address=fixture->target;
		fixture->mutation_status=efi_domain_allocate_pages(fixture->domain,allocate_address,efi_rs_data,1,&address);
		if(fixture->mutation_status!=EFI_SUCCESS)return EIO;
		fixture->allocated=true;
		memory_map ram={.base=fixture->target,.size=PAGE_SIZE,.type=MEM_HEAP,.flags={.num=MEM_FLAG_RW}};
		strlcpy(ram.name,"efi-map-capture-emit",sizeof(ram.name));
		fixture->ram_status=mm_add_phy_mem(&ram);
	}
	if(index>=CAPTURE_MAP_CAPACITY)return ENOSPC;
	fixture->map[index]=*descriptor;
	return 0;
}

static const efi_memory_descriptor*covering(const efi_memory_descriptor*map,size_t count,uintn_t address){
	for(size_t i=0;i<count;i++){
		uintn_t first=map[i].physical_start.uintn;
		if(address>=first&&address-first<map[i].pages*PAGE_SIZE)return &map[i];
	}
	return NULL;
}

static int allocate_concurrently(void*data){
	capture_worker*worker=data;
	__atomic_store_n(&worker->ready,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&worker->stop,__ATOMIC_ACQUIRE)){
		page*p=alloc_pages_flags(0,0);
		if(p)free_page(p);
		__atomic_add_fetch(&worker->iterations,1,__ATOMIC_RELEASE);
		task_yield();
	}
	return 0;
}

static void concurrent_capture(capture_fixture*fixture){
	capture_worker worker={0};
	task*child=task_create_kernel_ex("efi-map-writer",allocate_concurrently,&worker,TASK_PRIORITY_DEFAULT,false);
	if(!check(child!=NULL,"create a producer of concurrent real host physical allocations"))return;
	if(task_start(child)){
		check(false,"start the concurrent memory map writer");
		task_free(child);
		return;
	}
	while(!__atomic_load_n(&worker.ready,__ATOMIC_ACQUIRE))task_yield();
	bool captured=true,ordered=true;
	uint64_t began=timer_read_milliseconds();
	for(unsigned i=0;i<16;i++){
		size_t count=CAPTURE_MAP_CAPACITY;
		uintn_t key=0;
		efi_status status=efi_domain_get_memory_map(fixture->domain,fixture->map,&count,&key);
		if(status!=EFI_SUCCESS||count>CAPTURE_MAP_CAPACITY){
			captured=false;
			break;
		}
		for(size_t n=0;n<count;n++){
			const efi_memory_descriptor*entry=fixture->map+n;
			if(!entry->pages||entry->physical_start.uintn%PAGE_SIZE)ordered=false;
			if(n&&fixture->map[n-1].physical_start.uintn+fixture->map[n-1].pages*PAGE_SIZE>entry->physical_start.uintn)ordered=false;
		}
		task_yield();
	}
	__atomic_store_n(&worker.stop,true,__ATOMIC_RELEASE);
	int result=-1;
	check(!task_join(child,&result)&&!result,"the concurrent allocation producer stops and joins cleanly");
	check(worker.iterations>0,"the concurrent producer performed physical allocation and release");
	check(captured&&ordered,"whole-machine captures remain coherent and available with concurrent allocation activity");
	log_debug("EFI concurrent capture timing:16 queries in %"FMT_U64" ms",timer_read_milliseconds()-began);
}

static void guard_test(capture_fixture*fixture){
	mm_inventory_capture_guard first,second;
	mm_physical_use expected=MM_PHYSICAL_UNMANAGED;
	mm_inventory_page_uses(fixture->target,&expected,1);
	uintn_t initial_irqs=irq_save();
	irq_restore(initial_irqs);
	while(!mm_inventory_capture_begin(&first))task_yield();
	bool collision=!mm_inventory_capture_begin(&second);
	mm_physical_use use=MM_PHYSICAL_UNMANAGED;
	mm_inventory_page_uses_locked(fixture->target,&use,1);
	uint64_t captured=first.version;
	mm_inventory_capture_end(&first);
	check(collision,"a nested capture fails without waiting on a lock held by the caller");
	check(use==expected&&captured>0,"locked readers preserve real page ownership and capture a real inventory version");
	spinlock*last=NULL;
	FOREACH_INITDATA(INITDATA_MM_INVENTORY_LOCK,item)last=item.data->value;
	bool partial=false;
	if(last){
		uintn_t flags=spinlock_lock_irqsave(last);
		partial=!mm_inventory_capture_begin(&second);
		spinlock_unlock_irqrestore(last,flags);
	}
	/* Another CPU may hold one of the locks for a moment; one left locked above never comes free. */
	bool acquired=false;
	for(unsigned i=0;i<10000&&!(acquired=mm_inventory_capture_begin(&first));i++)task_yield();
	if(acquired)mm_inventory_capture_end(&first);
	uintn_t final_irqs=irq_save();
	irq_restore(final_irqs);
	check(partial&&acquired,"capture unwinds every earlier lock when the final source is unavailable");
	check(initial_irqs==final_irqs,"successful and failed captures restore the caller's interrupt state");
}

static void cross_chunk_test(capture_fixture*fixture){
	efi_domain*other=efi_domain_create(10,EFI_EXECUTION_EL0);
	efi_memory_region*region=NULL;
	uintn_t allocation=0;
	if(!check(other!=NULL,"create a large ownership span crossing multiple capture chunks"))return;
	bool allocated=efi_domain_allocate_pages(other,allocate_any_pages,efi_rs_data,513,&allocation)==EFI_SUCCESS;
	check(allocated,"allocate513 explicitly typed pages in another Runtime");
	efi_status status=efi_domain_allocate_region(other,efi_loader_data,513*PAGE_SIZE,VM_READ|VM_WRITE,&region);
	check(status==EFI_SUCCESS,"allocate an external pinned region crossing capture chunk boundaries");
	size_t count=CAPTURE_MAP_CAPACITY;
	uintn_t key=0;
	status=efi_domain_get_memory_map(fixture->domain,fixture->map,&count,&key);
	check(status==EFI_SUCCESS,"capture large domains and external regions from another viewer");
	if(status==EFI_SUCCESS&&count<=CAPTURE_MAP_CAPACITY){
		if(allocated){
			const efi_memory_descriptor*first=covering(fixture->map,count,allocation);
			const efi_memory_descriptor*last=covering(fixture->map,count,allocation+512*PAGE_SIZE);
			check(
				first&&last&&first->type==efi_rs_data&&last->type==efi_rs_data&&
				(first->attribute&EFI_MEMORY_RUNTIME)&&(last->attribute&EFI_MEMORY_RUNTIME),
				"typed Runtime allocation overlay retains first and final pages across chunks"
			);
			const efi_memory_descriptor*tail=covering(fixture->map,count,allocation+513*PAGE_SIZE);
			check(tail&&tail->type==efi_reserved_memory_type,"foreign pool tail remains reserved rather than spilling the prior type");
		}
		if(region){
			uintn_t start=mm_pinned_phys(region->memory);
			const efi_memory_descriptor*first=covering(fixture->map,count,start);
			const efi_memory_descriptor*last=covering(fixture->map,count,start+mm_pinned_size(region->memory)-PAGE_SIZE);
			check(
				first&&last&&first->type==efi_loader_data&&last->type==efi_loader_data&&
				(first->attribute&EFI_MEMORY_XP)&&(last->attribute&EFI_MEMORY_XP),
				"external region overlay includes complete backing and permissions across chunks"
			);
		}
	}
	if(region)(void)efi_domain_release_region(other,region);
	if(allocated)(void)efi_domain_free_pages(other,allocation,513);
	(void)efi_domain_destroy(other);
	efi_domain_unref(other);
}

static int efi_map_capture_selftest(void){
	capture_fixture fixture={.mutation_status=EFI_NOT_READY};
	efi_domain_info info;
	uintn_t key=0;
	size_t count=0;
	passed=failed=0;
	fixture.domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	fixture.map=malloc(CAPTURE_MAP_CAPACITY*sizeof(*fixture.map));
	check(fixture.domain&&fixture.map,"create a Runtime and output storage before querying the physical map");
	if(!fixture.domain||!fixture.map)goto done;
	if(efi_domain_query(fixture.domain,&info)){
		check(false,"query the Runtime's real physical allocation pool");
		goto done;
	}
	fixture.target=info.physical_start;
	guard_test(&fixture);
	efi_status status=efi_domain_walk_memory_map(fixture.domain,mutate_while_emitting,&fixture,&count,&key);
	check(status==EFI_SUCCESS,"emitting after capture may allocate memory without invalidating the captured map");
	check(fixture.attempts==1&&fixture.mutation_status==EFI_SUCCESS,"the emit callback executes once and performs a real typed EFI allocation");
	check(!efi_domain_map_key_current(fixture.domain,key),"return the validated capture's MapKey rather than a key from after output mutation");
	check(fixture.ram_status==EBUSY,"RAM preflight refuses an in-use capture buffer without recursive mutex waiting");
	if(status==EFI_SUCCESS&&count<=CAPTURE_MAP_CAPACITY){
		const efi_memory_descriptor*entry=covering(fixture.map,count,fixture.target);
		check(entry&&entry->type==efi_conventional_memory,"the immutable captured map retains the allocation target's earlier free state");
		const uint64_t required=EFI_MEMORY_RUNTIME|EFI_MEMORY_UC|EFI_MEMORY_XP;
		bool valid=true;
		for(size_t i=0;i<count;i++){
			const efi_memory_descriptor*range=fixture.map+i;
			if(range->type==efi_mmio&&(range->attribute&required)!=required)valid=false;
		}
		check(valid,"physical device windows keep runtime, uncached and non-executable attributes");
	}
	count=CAPTURE_MAP_CAPACITY;
	status=efi_domain_get_memory_map(fixture.domain,fixture.map,&count,&key);
	check(status==EFI_SUCCESS,"a subsequent query captures the post-output memory state");
	if(status==EFI_SUCCESS&&count<=CAPTURE_MAP_CAPACITY){
		const efi_memory_descriptor*entry=covering(fixture.map,count,fixture.target);
		check(entry&&entry->type==efi_rs_data&&(entry->attribute&EFI_MEMORY_RUNTIME),"the next capture includes the real Runtime Services allocation");
		check(efi_domain_map_key_current(fixture.domain,key),"a later successful capture cannot return the earlier pre-mutation key");
	}
	memory_map existing={0};
	bool found=mm_get_phy_map_item(&existing,MEM_HEAP,0);
	check(found,"find an existing real RAM bank for metadata reservation growth");
	if(found){
		/* Re-register the identical real bank, not an invented physical range. */
		int registered=mm_add_phy_mem(&existing);
		check(registered==EEXIST,
			"identical RAM registration is rejected before mutating the real map");
		count=CAPTURE_MAP_CAPACITY;
		status=efi_domain_get_memory_map(fixture.domain,fixture.map,&count,&key);
		check(status==EFI_SUCCESS,"capture remains available after RAM preflight grows its shared metadata storage");
		if(status==EFI_SUCCESS&&count<=CAPTURE_MAP_CAPACITY){
			const efi_memory_descriptor*entry=covering(fixture.map,count,fixture.target);
			check(entry&&entry->type==efi_rs_data,"RAM metadata growth preserves existing EFI allocation ownership");
		}
	}
	cross_chunk_test(&fixture);
	concurrent_capture(&fixture);
	uint64_t began=timer_read_milliseconds();
	bool repeated=true;
	for(unsigned i=0;i<16;i++){
		count=CAPTURE_MAP_CAPACITY;
		status=efi_domain_get_memory_map(fixture.domain,fixture.map,&count,&key);
		if(status!=EFI_SUCCESS||count>CAPTURE_MAP_CAPACITY){
			repeated=false;
			break;
		}
		const efi_memory_descriptor*entry=covering(fixture.map,count,fixture.target);
		if(!entry||entry->type!=efi_rs_data||!(entry->attribute&EFI_MEMORY_RUNTIME))repeated=false;
	}
	check(repeated,"repeated whole-map capture preserves actual allocation ownership and valid descriptors");
	log_debug("EFI capture timing:16 queries in %"FMT_U64" ms",timer_read_milliseconds()-began);
done:
	if(fixture.allocated)(void)efi_domain_free_pages(fixture.domain,fixture.target,1);
	free(fixture.map);
	if(fixture.domain){
		(void)efi_domain_destroy(fixture.domain);
		efi_domain_unref(fixture.domain);
	}
	log_info("EFI map capture self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_map_capture,"efi-map-capture","EFI capture before map output",efi_map_capture_selftest,SELFTEST_DEFAULT);
