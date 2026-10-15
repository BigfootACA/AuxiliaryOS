/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-domain-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<kernel/task/context.h>
#include<kernel/task/task.h>
#include<kernel/mm/vma.h>
#include<kernel/firmware/efi-domain.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static void default_tests(void){
	efi_domain*old=efi_domain_default_get(),*other=efi_domain_default_get(),*replacement=NULL,*found=NULL;
	efi_domain_info before={0},after={0};
	check(old&&other&&old==other,"default Runtime requests share one execution domain");
	if(!old||!other)goto done;
	check(
		!efi_domain_query(old,&before)&&before.id==1&&(before.execution==EFI_EXECUTION_EL0||before.execution==EFI_EXECUTION_EL1),
		"default Runtime has a stable identity and usable execution level"
	);
	check(efi_domain_destroy(old)==0,"destroy the current default Runtime");
	replacement=efi_domain_default_get();
	check(replacement&&replacement!=old,"recreate a destroyed default Runtime");
	if(replacement){
		check(!efi_domain_query(replacement,&after)&&after.id==1&&after.generation==before.generation+1,"default reconstruction advances its generation");
		found=efi_domain_find_get(1);
		check(found==replacement,"registry lookup returns the reconstructed default");
	}
	check(efi_domain_mm_get(old)==NULL,"the old generation cannot obtain a live address space");
	check(efi_domain_destroy(old)==EALREADY,"default destruction cannot run twice");
done:
	efi_domain_unref(found);
	efi_domain_unref(replacement);
	efi_domain_unref(other);
	efi_domain_unref(old);
}

static void allocation_tests(efi_domain*domain,efi_domain*foreign){
	efi_domain_info info={0},after={0};
	mm_struct*mm=efi_domain_mm_get(domain),*same=efi_domain_mm_get(domain),*other=efi_domain_mm_get(foreign);
	uintn_t pages=0,pool=0,owned=0,address;
	uint32_t value=0x87654321,readback=0;
	efi_memory_descriptor map[16];
	size_t count=ARRAY_SIZE(map);
	uint64_t generation=0,again=0;
	check(mm&&same&&mm==same&&mm!=other,"one domain shares its mm and other domains remain separate");
	check(!efi_domain_query(domain,&info),"query an independent Runtime");
	check(efi_domain_allocate_pages(domain,allocate_any_pages,efi_loader_data,4,&pages)==EFI_SUCCESS,"allocate owned EFI pages");
	check(pages>=info.physical_start&&pages<info.physical_start+info.pages*PAGE_SIZE,"AllocatePages returns real reserved physical addresses");
	if(pages&&mm){
		check(
			!mm_copy_to_user(mm,pages,&value,sizeof(value))&&!mm_copy_from_user(same,&readback,pages,sizeof(readback))&&readback==value,
			"same-domain address spaces share allocated data"
		);
		check(mm_copy_from_user(other,&readback,pages,sizeof(readback))==EFAULT,"another Runtime cannot read this allocation");
		check(efi_domain_free_pages(foreign,pages,1)==EFI_NOT_FOUND,"another Runtime cannot release this allocation");
		check(efi_domain_free_pool(domain,pages)==EFI_INVALID_PARAMETER,"FreePool rejects AllocatePages storage");
		check(efi_domain_free_pages(domain,pages+1,1)==EFI_INVALID_PARAMETER,"FreePages rejects misaligned pointers");
		check(efi_domain_free_pages(domain,pages+PAGE_SIZE,1)==EFI_SUCCESS,"FreePages supports a partial release");
		check(efi_domain_free_pages(domain,pages,4)==EFI_NOT_FOUND,"FreePages rejects a range crossing a freed hole");
		check(!mm_copy_from_user(mm,&readback,pages,sizeof(readback))&&readback==value,"a rejected free preserves the remaining allocation");
		address=pages+PAGE_SIZE;
		check(
			efi_domain_allocate_pages(domain,allocate_address,efi_bs_code,1,&address)==EFI_SUCCESS&&address==pages+PAGE_SIZE,
			"AllocateAddress reuses the requested free physical page"
		);
		check(efi_domain_free_pages(domain,pages,4)==EFI_SUCCESS,"release a fully covered range from page allocations");
		check(efi_domain_free_pages(domain,pages,1)==EFI_NOT_FOUND,"reject repeated page release");
	}
	check(efi_domain_allocate_pool(domain,efi_bs_data,PAGE_SIZE+7,&pool)==EFI_SUCCESS,"allocate an EFI pool buffer");
	if(pool){
		check(efi_domain_free_pages(domain,pool,1)==EFI_NOT_FOUND,"FreePages cannot release a pool's internal page backing");
		check(efi_domain_free_pool(domain,pool+1)==EFI_INVALID_PARAMETER,"FreePool rejects interior byte pointers");
		check(efi_domain_free_pool(domain,pool+PAGE_SIZE)==EFI_INVALID_PARAMETER,"FreePool rejects interior page pointers");
		check(efi_domain_free_pool(foreign,pool)==EFI_INVALID_PARAMETER,"FreePool rejects another Runtime's pool");
		check(efi_domain_free_pool(domain,pool)==EFI_SUCCESS,"release the original pool pointer");
		check(efi_domain_free_pool(domain,pool)==EFI_INVALID_PARAMETER,"reject repeated pool release");
	}
	check(efi_domain_allocate_owned(domain,efi_loader_code,1,VM_READ|VM_EXEC,&owned)==EFI_SUCCESS,"reserve an object-owned executable page");
	if(owned){
		check(efi_domain_free_pages(domain,owned,1)==EFI_NOT_FOUND,"FreePages cannot release image or table objects");
		check(efi_domain_free_pool(domain,owned)==EFI_INVALID_PARAMETER,"FreePool cannot release image or table objects");
		check(efi_domain_memory_snapshot(domain,map,&count,&generation)==EFI_SUCCESS,"snapshot the domain's typed physical pool");
		bool found=false;
		for(size_t i=0;i<count;i++)if(map[i].physical_start.uintn==owned){
			found=map[i].type==efi_loader_code&&(map[i].attribute&EFI_MEMORY_RO)&&!(map[i].attribute&EFI_MEMORY_XP);
		}
		check(found,"snapshot executable object permissions and requested memory type");
		count=ARRAY_SIZE(map);
		check(efi_domain_memory_snapshot(domain,map,&count,&again)==EFI_SUCCESS&&again==generation,"snapshot queries do not change their memory generation");
		check(efi_domain_free_owned(domain,owned,1)==EFI_SUCCESS,"the owning kernel object can release its own backing");
	}
	address=info.physical_start+info.pages*PAGE_SIZE-1;
	check(efi_domain_allocate_pages(domain,allocate_max_address,efi_rs_data,1,&address)==EFI_SUCCESS,"allocate below an inclusive maximum physical address");
	check(address==info.physical_start+(info.pages-1)*PAGE_SIZE,"AllocateMaxAddress chooses a permitted high page");
	count=ARRAY_SIZE(map);
	check(efi_domain_memory_snapshot(domain,map,&count,&again)==EFI_SUCCESS&&again>generation,"an actual allocation advances the pool map generation");
	bool runtime=false;
	for(size_t i=0;i<count;i++)if(map[i].type==efi_rs_data)runtime=(map[i].attribute&(EFI_MEMORY_RUNTIME|EFI_MEMORY_XP))==(EFI_MEMORY_RUNTIME|EFI_MEMORY_XP);
	check(runtime,"runtime-service data retains its runtime and execute-protection attributes");
	check(efi_domain_free_pages(domain,address,1)==EFI_SUCCESS,"release an explicit runtime-data allocation");
	check(!efi_domain_query(domain,&after)&&after.free_pages==info.free_pages,"all normal allocation paths restore the Runtime quota");
	address=0;
	check(
		efi_domain_allocate_pages(domain,allocate_any_pages,efi_conventional_memory,1,&address)==EFI_INVALID_PARAMETER,
		"reject invalid AllocatePages memory types"
	);
	check(efi_domain_allocate_pool(domain,efi_persistent_memory,1,&address)==EFI_INVALID_PARAMETER,"reject invalid AllocatePool memory types");
	check(efi_domain_allocate_pool(domain,efi_bs_data,SIZE_MAX,&address)==EFI_OUT_OF_RESOURCES,"reject overflowing pool sizes");
	check(efi_domain_allocate_pages(domain,allocate_any_pages,efi_bs_data,info.pages+1,&address)==EFI_SUCCESS,
		"grow beyond the initial reservation using actually free physical memory");
	if(address)check(efi_domain_free_pages(domain,address,info.pages+1)==EFI_SUCCESS,"fully release an additional allocation arena");
	count=0;
	check(efi_domain_memory_snapshot(domain,NULL,&count,&again)==EFI_BUFFER_TOO_SMALL&&count>=1,"a sizing snapshot includes retained conventional arenas");
	mm_unref(other);
	mm_unref(same);
	mm_unref(mm);
}

static int allocation_worker(void*argument){
	efi_domain*domain=argument;
	int result=0;
	for(unsigned i=0;i<32;i++){
		uintn_t address=0;
		if(efi_domain_allocate_pool(domain,efi_bs_data,17,&address)!=EFI_SUCCESS){
			result=EIO;
			break;
		}
		if(efi_domain_free_pool(domain,address)!=EFI_SUCCESS){
			result=EIO;
			break;
		}
	}
	efi_domain_unref(domain);
	return result;
}

static void concurrency_tests(efi_domain*domain){
	task*workers[4]={0};
	efi_domain_info before={0},after={0};
	check(!efi_domain_query(domain,&before),"read quota before concurrent memory service calls");
	for(size_t i=0;i<ARRAY_SIZE(workers);i++){
		efi_domain_ref(domain);
		workers[i]=task_create_kernel_ex("efi-alloc-test",allocation_worker,domain,TASK_PRIORITY_DEFAULT,false);
		if(!workers[i])efi_domain_unref(domain);
		else if(task_start(workers[i])){
			task_free(workers[i]);
			workers[i]=NULL;
			efi_domain_unref(domain);
		}
		check(workers[i]!=NULL,"start a concurrent EFI allocator worker");
	}
	for(size_t i=0;i<ARRAY_SIZE(workers);i++)if(workers[i]){
		int result=-1;
		check(!task_join(workers[i],&result)&&result==0,"concurrent pool operations retain valid ownership");
	}
	check(
		!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before),
		"concurrent memory calls leave no outstanding pool allocations"
	);
}

static int efi_domain_selftest(void){
	efi_domain*domain=NULL,*foreign=NULL,*found=NULL;
	efi_domain_info info={0};
	uintn_t address=0;
	mm_struct*mm=NULL;
	uint32_t value=0;
	passed=failed=0;
	efi_domain*el1=efi_domain_create(2,EFI_EXECUTION_EL1);
	bool selected=errno==ENOTSUP;
	if(el1)selected=!efi_domain_query(el1,&info)&&info.execution==EFI_EXECUTION_EL1;
	check(selected,"explicit EL1 either selects the requested engine or reports unavailable");
	if(el1){
		(void)efi_domain_destroy(el1);
		efi_domain_unref(el1);
	}
	default_tests();
	domain=efi_domain_create(6,EFI_EXECUTION_AUTO);
	foreign=efi_domain_create(6,EFI_EXECUTION_EL0);
	check(domain&&foreign,"create independent EFI Runtime objects");
	if(!domain||!foreign)goto done;
	allocation_tests(domain,foreign);
	concurrency_tests(domain);
	check(!efi_domain_query(domain,&info),"query a Runtime before its destruction");
	found=efi_domain_find_get(info.id);
	check(found==domain,"registry lookup pins a live independent Runtime");
	mm=efi_domain_mm_get(domain);
	check(efi_domain_allocate_pages(domain,allocate_any_pages,efi_loader_data,1,&address)==EFI_SUCCESS,"allocate a page before Runtime destruction");
	check(efi_domain_destroy(domain)==0,"destroy an independent Runtime");
	check(efi_domain_find_get(info.id)==NULL,"destroyed Runtime leaves the registry");
	check(efi_domain_allocate_pool(domain,efi_bs_data,1,&address)==EFI_ABORTED,"destroyed Runtime refuses new service calls");
	check(mm_copy_from_user(mm,&value,address,sizeof(value))==EFAULT,"Runtime destruction revokes mappings even when an mm reference survives");
done:
	mm_unref(mm);
	efi_domain_unref(found);
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if(foreign){
		(void)efi_domain_destroy(foreign);
		efi_domain_unref(foreign);
	}
	log_info("EFI domain self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_domain,"efi-domain","EFI execution domain self test",efi_domain_selftest,SELFTEST_DEFAULT);
