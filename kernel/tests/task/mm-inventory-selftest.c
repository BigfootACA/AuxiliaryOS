/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "mm-inventory-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<kernel/mm/inventory.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/mm/vma.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<mmu.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static uintn_t physical_page(mm_struct*mm,uintn_t address){
	uint8_t level=0;
	table_desc*entry=mmu_lookup_map_in(mm->root,address,&level);
	return entry&&entry->valid&&level==MMU_LAST_LEVEL?ADDR_FROM_PAGE(entry->page):0;
}

static mm_physical_use use_at(uintn_t address){
	mm_physical_use use=MM_PHYSICAL_UNMANAGED;
	mm_inventory_page_uses(address,&use,1);
	return use;
}

static void span_tests(void){
	uintn_t physical=round_down(mm_virt_to_phys((uintn_t)span_tests),PAGE_SIZE);
	bool execute=false;
	size_t limit=512*PAGE_SIZE;
	size_t span=mm_inventory_kernel_execute_span(physical,limit,&execute);
	check(span&&span<=limit&&!(span%PAGE_SIZE)&&execute,"executable kernel image span reports a bounded aligned real MMU leaf");
	bool matches=span!=0;
	for(size_t at=0;at<span;at+=PAGE_SIZE)matches&=mm_inventory_kernel_executable(physical+at)==execute;
	check(matches,"every page in executable span agrees with independent direct-map lookup");
	page*p=alloc_page();
	check(p!=NULL,"allocate a non-executable managed kernel span fixture");
	if(p){
		span=mm_inventory_kernel_execute_span(page_to_phys(p),PAGE_SIZE,&execute);
		check(
			span==PAGE_SIZE&&!execute&&use_at(page_to_phys(p))==MM_PHYSICAL_KERNEL,
			"ordinary managed RAM remains kernel data without per-page direct-map rescanning"
		);
		free_page(p);
	}
	check(!mm_inventory_kernel_execute_span(physical+1,PAGE_SIZE,&execute),"executable span rejects unaligned physical input");
	check(!mm_inventory_kernel_execute_span(physical,PAGE_SIZE+1,&execute),"executable span rejects a partial-page extent");
	check(!mm_inventory_kernel_execute_span(physical,PAGE_SIZE,NULL),"executable span requires its output permission flag");
	check(!mm_inventory_kernel_execute_span(UINTN_MAX-PAGE_SIZE+1,PAGE_SIZE,&execute),"executable span rejects address overflow");
}

static int mm_inventory_selftest(void){
	mm_struct*mm=mm_new(),*child=NULL,*privileged=NULL;
	uintn_t address=0x180000,physical=0;
	uint32_t value=0x1234;
	page*pin=NULL;
	uint64_t version;
	passed=failed=0;
	span_tests();
	check(mm!=NULL,"create an address space for physical-use accounting");
	if(!mm)goto done;
	check(!mm_map_area(mm,address,PAGE_SIZE,VM_READ|VM_WRITE|VM_EXEC,VM_PRIVATE|VM_ANON,NULL,0),"declare an executable user region");
	check(!mm_write_user(mm,address,&value,sizeof(value)),"populate executable physical backing");
	physical=physical_page(mm,address);
	check(physical&&use_at(physical)==MM_PHYSICAL_USER_CODE,"classify real executable user PTE backing as user code");
	if(!physical)goto done;
	pin=phys_to_page(physical);
	check(page_ref_inc(pin)>1,"retain physical backing through mapping teardown tests");
	child=mm_clone(mm);
	check(child&&physical_page(child,address)==physical,"clone shares the original physical code page");
	check(use_at(physical)==MM_PHYSICAL_USER_CODE,"shared COW code remains code after owner_mm is cleared");
	if(child){
		check(!mm_protect_area(child,address,PAGE_SIZE,VM_READ|VM_WRITE),"remove execute permission from one alias");
		check(use_at(physical)==MM_PHYSICAL_USER_CODE,"another executable alias retains the physical code classification");
	}
	check(!mm_protect_area(mm,address,PAGE_SIZE,VM_READ|VM_WRITE),"remove the final executable alias");
	check(use_at(physical)==MM_PHYSICAL_USER_DATA,"the final execute-permission change reclassifies physical backing as user data");
	check(!mm_protect_area(mm,address,PAGE_SIZE,0),"protect a user mapping with PROT_NONE");
	check(use_at(physical)==MM_PHYSICAL_USER_DATA,"PROT_NONE retains physical user ownership");
	privileged=mm_new();
	check(privileged!=NULL,"create a privileged mapping alias fixture");
	if(privileged){
		memory_map_flags flags={.num=MEM_FLAG_ROX};
		check(!mmu_map_virt_to_phy(privileged->root,address,physical,PAGE_SIZE,MEM_KERNEL,flags),"install a privileged executable alias");
		check(use_at(physical)==MM_PHYSICAL_USER_DATA_KERNEL_CODE,"track privileged execution separately from non-executable user ownership");
		check(!mmu_unmap_virt(privileged->root,address,PAGE_SIZE),"remove the privileged executable alias");
		check(use_at(physical)==MM_PHYSICAL_USER_DATA,"removing the privileged alias preserves user data classification");
	}
	if(child){
		check(!mm_unmap_area(child,address,PAGE_SIZE),"remove the child physical mapping");
		check(use_at(physical)==MM_PHYSICAL_USER_DATA,"another data alias retains user ownership");
	}
	check(!mm_unmap_area(mm,address,PAGE_SIZE),"remove the final user mapping");
	check(use_at(physical)==MM_PHYSICAL_KERNEL,"unmapped retained backing returns to kernel allocation ownership");
	if(pin){
		if(page_ref_dec(pin)==0)free_page(pin);
		pin=NULL;
		check(use_at(physical)==MM_PHYSICAL_FREE,"released physical backing is reported free");
	}
	check(mm_inventory_read_begin(&version),"begin a non-allocating inventory snapshot");
	check(mm_inventory_snapshot_valid(version),"an unchanged snapshot version remains valid");
	uint64_t update_version=0;
	mm_inventory_update_begin();
	check(!mm_inventory_snapshot_valid(version),"an in-progress mapping update excludes snapshot consumers");
	mm_inventory_update_begin();
	mm_inventory_update_end();
	check(!mm_inventory_read_begin(&update_version),"a nested update cannot publish its outer guard as complete");
	mm_inventory_update_end();
	check(mm_inventory_snapshot_valid(version),"an unchanged physical classification preserves its generation after mapping updates");
	mm_inventory_update_begin();
	mm_inventory_write_begin();
	mm_inventory_write_end();
	mm_inventory_update_end();
	check(!mm_inventory_snapshot_valid(version),"a physical change nested inside an update retains its invalidation history");
	check(mm_inventory_read_begin(&version),"capture a fresh generation after the nested physical change");
	mm_inventory_write_begin();
	check(!mm_inventory_snapshot_valid(version),"a concurrent inventory writer invalidates the snapshot");
	mm_inventory_write_begin();
	mm_inventory_write_end();
	check(!mm_inventory_read_begin(&version),"nested writers do not prematurely publish a stable snapshot");
	mm_inventory_write_end();
	check(mm_inventory_read_begin(&version)&&mm_inventory_snapshot_valid(version),"the final writer publishes a new stable generation");
	page*kernel=alloc_page();
	check(kernel&&use_at(page_to_phys(kernel))==MM_PHYSICAL_KERNEL,"ordinary allocated pages retain kernel ownership");
	check(!mm_inventory_snapshot_valid(version),"ordinary host allocation invalidates the physical inventory key");
	free_page(kernel);
	check(!mm_inventory_snapshot_valid(version),"restoring a physical allocation to free memory cannot resurrect an old key");
done:
	mm_unref(privileged);
	mm_unref(child);
	mm_unref(mm);
	if(pin&&page_ref_dec(pin)==0)free_page(pin);
	log_info("physical inventory self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(mm_inventory,"mm-inventory","physical inventory accounting self test",mm_inventory_selftest,SELFTEST_DEFAULT);
