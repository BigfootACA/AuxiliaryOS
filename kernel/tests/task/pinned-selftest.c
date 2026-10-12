/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "pinned-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/pinned.h>
#include<kernel/mm/swap.h>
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

static uintn_t mapping_phys(mm_struct*mm,uintn_t address){
	uint8_t level=0;
	table_desc*descriptor=mmu_lookup_map_in(mm->root,address,&level);
	return descriptor&&descriptor->valid&&level==3?ADDR_FROM_PAGE(descriptor->page):UINTN_MAX;
}

static void instruction_copy_tests(mm_struct*mm,mm_pinned_region*region,uintn_t base,uint32_t value){
	uintn_t alias=base+64*PAGE_SIZE;
	uint32_t copied=UINT32_MAX;
	check(
		mm_copy_from_executable(mm,&copied,base,sizeof(copied))==EFAULT&&copied==UINT32_MAX,
		"readable data cannot become an instruction fetch without execute permission"
	);
	check(
		!mm_map_pinned(mm,alias,region,0,PAGE_SIZE,VM_READ|VM_EXEC)&&
		!mm_copy_from_executable(mm,&copied,alias,sizeof(copied))&&copied==value,
		"read the actual pinned RX alias rather than treating its virtual address as physical"
	);
	check(!mm_protect_area(mm,alias,PAGE_SIZE,VM_READ),"revoke execute permission on the actual instruction view");
	copied=UINT32_MAX;
	check(
		mm_copy_from_executable(mm,&copied,alias,sizeof(copied))==EFAULT&&copied==UINT32_MAX&&
		!mm_copy_from_user(mm,&copied,alias,sizeof(copied))&&copied==value,
		"instruction reads reject NX while ordinary readable copies remain valid"
	);
	check(!mm_protect_area(mm,alias,PAGE_SIZE,VM_READ|VM_EXEC),"restore execute permission without granting write access");
	check(!mm_copy_from_executable(mm,&copied,alias,sizeof(copied))&&copied==value,"readonly RX mappings remain valid instruction sources");
	check(!mm_unmap_pinned(mm,alias,PAGE_SIZE),"revoke the mapped RX alias");
	check(mm_copy_from_executable(mm,&copied,alias,sizeof(copied))==EFAULT,"instruction copies reject a revoked alias while backing stays pinned");
	check(
		mm_copy_from_executable(mm,&copied,UINTN_MAX,sizeof(copied))==EFAULT&&
		mm_copy_from_executable(NULL,&copied,base,sizeof(copied))==EINVAL&&
		mm_copy_from_executable(mm,NULL,base,sizeof(copied))==EINVAL,
		"instruction reads retain user bounds and invalid-argument checks"
	);
}

static int pinned_selftest(void){
	mm_pinned_region*region=mm_pinned_alloc(2);
	mm_struct*mm=mm_new(),*child=NULL;
	uintn_t base;
	uint32_t value=0x54321098,readback=0;
	passed=failed=0;
	check(region&&mm,"create pinned physical backing and an address space");
	if(!region||!mm)goto done;
	base=mm_pinned_phys(region);
	check(mm_pinned_size(region)==4*PAGE_SIZE,"reserve the requested contiguous physical pages");
	check(mm_map_pinned(mm,base,region,0,4*PAGE_SIZE,VM_READ|VM_WRITE)==0,"install a physical identity mapping");
	check(mapping_phys(mm,base)==base&&mapping_phys(mm,base+3*PAGE_SIZE)==base+3*PAGE_SIZE,"page tables preserve the real physical addresses");
	check(mm_copy_to_user(mm,base,&value,sizeof(value))==0,"write through the pinned user mapping");
	memcpy(&readback,mm_pinned_data(region),sizeof(readback));
	check(readback==value,"the user mapping aliases the owned backing directly");
	check(mm_map_pinned(mm,base,region,0,PAGE_SIZE,VM_READ)==EEXIST,"reject overlaps without replacing the existing mapping");
	check(mm_copy_to_user(mm,base,&value,sizeof(value))==0,"an overlap failure preserves existing write permissions");
	instruction_copy_tests(mm,region,base,value);
	check(mm_map_pinned(mm,base+8*PAGE_SIZE,region,4*PAGE_SIZE,PAGE_SIZE,VM_READ)==EINVAL,"reject ranges outside the physical object");
	check(mm_remap_area(mm,base,4*PAGE_SIZE,8*PAGE_SIZE,true)==0,"mremap cannot move pinned physical backing");
	check(mm_migrate_user_page(mm,base)!=0&&mapping_phys(mm,base)==base,"compaction cannot replace pinned backing");
	check(mm_reclaim_address_space(mm,4,MM_RECLAIM_FILE|MM_RECLAIM_SWAP)==0,"direct reclaim cannot drop pinned backing");
	child=mm_clone(mm);
	check(child!=NULL,"clone an address space containing pinned mappings");
	if(child){
		value=0xABCDEF01;
		check(mapping_phys(child,base)==base,"the child retains the original physical mapping");
		check(mm_copy_to_user(child,base,&value,sizeof(value))==0,"the child writes shared physical backing");
		check(mm_copy_from_user(mm,&readback,base,sizeof(readback))==0&&readback==value,"cloning does not introduce COW into pinned backing");
		check(mm_protect_area(child,base+PAGE_SIZE,PAGE_SIZE,VM_READ)==0,"split a pinned VMA to change page permissions");
		check(mm_copy_to_user(child,base+PAGE_SIZE,&value,sizeof(value))==EFAULT,"split mappings enforce their new permissions");
	}
	check(mm_unmap_pinned(mm,base+PAGE_SIZE,PAGE_SIZE)==0,"release a middle range with a prepared VMA split");
	check(mm_copy_from_user(mm,&readback,base+PAGE_SIZE,sizeof(readback))==EFAULT,"a released pinned range is inaccessible");
	check(mm_unmap_pinned(mm,base,4*PAGE_SIZE)==ENOENT,"reject a release spanning an unallocated hole");
	check(mapping_phys(mm,base)==base&&mapping_phys(mm,base+2*PAGE_SIZE)==base+2*PAGE_SIZE,"a failed release preserves every remaining mapping");
	mm_pinned_unref(region);
	region=NULL;
	mm_unref(mm);
	mm=NULL;
	if(child){
		check(mm_copy_from_user(child,&readback,base,sizeof(readback))==0&&readback==value,"surviving VMAs retain backing after its creator and parent release it");
	}
done:
	mm_unref(child);
	mm_unref(mm);
	mm_pinned_unref(region);
	log_info("pinned memory self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(pinned,"pinned","pinned physical memory self test",pinned_selftest,SELFTEST_DEFAULT);
