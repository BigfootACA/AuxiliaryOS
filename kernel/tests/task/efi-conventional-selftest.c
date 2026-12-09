/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "efi-conventional-test"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/mm/page.h>
#include<kernel/mm/inventory.h>
#include<kernel/mm/memory.h>
#include"../../uefi/domain/memory-arena.h"
#include"../../uefi/execution/arm64/cpu-state-private.h"
#include<mmu.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static table_desc*upper_leaf(mm_struct*view,uint64_t address,uint8_t*level){
	mmu_table*root=arm64_mmu_upper_root_for(view->root);
	if(!root)return NULL;
	return mmu_lookup_map_in(root,address,level);
}

static void exercise(bool external){
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0),*foreign=efi_domain_create(6,EFI_EXECUTION_EL0);
	mm_struct*mm=NULL;
	uintn_t address=0;
	const uint64_t marker=UINT64_C(0x1785f034ba901ce2);
	uint64_t value=0;
	size_t pages=external?257:3;
	if(!check(domain&&foreign,"create separate physical conventional-memory domains"))goto done;
	mm=efi_domain_mm_get(domain);
	if(!check(efi_domain_allocate_pages(domain,allocate_any_pages,efi_loader_data,pages,&address)==EFI_SUCCESS,
		"allocate explicit pages from a primary or extended conventional arena"))goto done;
	uintn_t middle=address+PAGE_SIZE;
	check(!mm_copy_to_user(mm,middle,&marker,sizeof(marker)),"populate a page that another firmware context will later revisit");
	uint64_t before=mm_inventory_version();
	check(efi_domain_free_pages(domain,middle,1)==EFI_SUCCESS,"FreePages returns a partial allocation to this Runtime's conventional pool");
	check(mm_inventory_version()!=before,"changing ownership still invalidates prior whole-machine MapKeys");
	check(!mm_copy_from_user(mm,&value,middle,sizeof(value))&&value==marker,"FreePages preserves actual physical bytes and identity access");
	check(!mm_copy_to_user(mm,middle,&marker,sizeof(marker)),"returned conventional physical memory remains writable in its owner Runtime");
	check(efi_domain_free_pages(domain,middle,1)==EFI_NOT_FOUND,"retained storage does not permit a repeated FreePages");
	check(efi_domain_free_pool(domain,middle)==EFI_INVALID_PARAMETER,"retained storage does not acquire pool provenance");
	check(efi_domain_free_pages(foreign,middle,1)==EFI_NOT_FOUND,"a foreign Runtime cannot free retained conventional backing");
	check(mm_copy_from_user(foreign->mm,&value,middle,sizeof(value))==EFAULT,"retained physical identity views remain private to their Runtime");
	efi_memory_descriptor map[64];
	size_t count=ARRAY_SIZE(map);
	uint64_t generation;
	bool conventional=false;
	if(efi_domain_memory_snapshot(domain,map,&count,&generation)==EFI_SUCCESS)for(size_t i=0;i<count;i++){
		if(middle<map[i].physical_start.uintn||middle-map[i].physical_start.uintn>=map[i].pages*PAGE_SIZE)continue;
		conventional=map[i].type==efi_conventional_memory&&map[i].attribute==(EFI_MEMORY_UC|EFI_MEMORY_WC|EFI_MEMORY_WT|EFI_MEMORY_WB);
	}
	check(conventional,"retained free pages report their true ConventionalMemory ownership and RAM cache capabilities");
	uintn_t reused=middle;
	check(efi_domain_allocate_pages(domain,allocate_address,efi_bs_data,1,&reused)==EFI_SUCCESS&&reused==middle,
		"AllocateAddress reuses the same reserved physical page without taking host backing twice");
	value=marker;
	check(!mm_copy_from_user(mm,&value,middle,sizeof(value))&&!value,"new explicit allocation initializes the reused page before publication");
	check(efi_domain_free_pages(domain,address,pages)==EFI_SUCCESS,"a combined release handles adjacent explicit allocations");
	efi_domain_info info;
	check(!efi_domain_query(domain,&info)&&info.pages==info.free_pages,"all pages return to a live Runtime's conventional pool");
	check(!mm_copy_from_user(mm,&value,address,sizeof(value)),"a fully released arena keeps physical storage mapped");
	mm_physical_use use=MM_PHYSICAL_FREE;
	mm_inventory_page_uses(address,&use,1);
	check(use!=MM_PHYSICAL_FREE,"the host allocator cannot reuse storage retained by a live Runtime");
	check(!efi_domain_destroy(domain),"Runtime destruction revokes the whole physical pool");
	check(mm_copy_from_user(mm,&value,address,sizeof(value))==EFAULT,
		"a surviving mm reference cannot retain access after Runtime destruction");
	if(external){
		mm_inventory_page_uses(address,&use,1);
		check(use==MM_PHYSICAL_FREE,"extended arena backing returns to the host only when its Runtime is destroyed");
	}
done:
	mm_unref(mm);
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if(foreign){
		(void)efi_domain_destroy(foreign);
		efi_domain_unref(foreign);
	}
}

static void revocation(void){
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	efi_memory_region*region=NULL;
	efi_arm64_cpu_state*state=NULL;
	mm_pinned_region*held=NULL;
	mm_struct*view=NULL;
	uintn_t physical=0;
	uint64_t value=UINT64_C(0x514ab9037dc1e226),copied=0;
	const uint64_t upper=UINT64_C(0xfffff00000000000);
	if(!check(domain&&efi_domain_allocate_region(domain,efi_bs_data,PAGE_SIZE,VM_READ|VM_WRITE,&region)==EFI_SUCCESS,
		"create object-owned physical storage for a true ownership-revocation test"))goto done;
	held=mm_pinned_ref(region->memory);
	physical=mm_pinned_phys(held);
	memcpy(mm_pinned_data(held),&value,sizeof(value));
	if(!check(!efi_arm64_cpu_prepare(domain)&&!efi_arm64_cpu_begin(domain,&state),"prepare isolated native translation caches"))goto done;
	view=mm_ref(state->native_mm);
	bool lower=!efi_arm64_native_map_locked(state,physical,ARM64_STAGE1_READ,NULL);
	bool high=!efi_arm64_upper_map_locked(state,upper,physical,VM_READ);
	uint8_t level=0;
	table_desc*entry=upper_leaf(view,upper,&level);
	bool mapped=entry&&entry->valid&&level==3&&ADDR_FROM_PAGE(entry->page)==physical;
	efi_arm64_cpu_end(state);
	check(lower&&high&&mapped&&!mm_copy_from_user(view,&copied,physical,sizeof(copied))&&copied==value,
		"warm real lower and upper mappings of object-owned physical backing");
	check(efi_domain_free_pages(domain,physical,1)==EFI_NOT_FOUND,"AllocatePages provenance still excludes an object-owned region");
	check(efi_domain_release_region(domain,region)==EFI_SUCCESS,"the real object owner relinquishes its physical region");
	region=NULL;
	entry=upper_leaf(view,upper,&level);
	check(mm_copy_from_user(view,&copied,physical,sizeof(copied))==EFAULT&&(!entry||!entry->valid),
		"actual ownership revocation retires both lower and upper cached leaves");
	if(!check(!efi_arm64_cpu_begin(domain,&state),"reenter firmware after ownership revocation"))goto done;
	lower=efi_arm64_native_map_locked(state,physical,ARM64_STAGE1_READ,NULL)==EFAULT;
	high=efi_arm64_upper_map_locked(state,upper,physical,VM_READ)==EFAULT;
	efi_arm64_cpu_end(state);
	check(lower&&high,"retired physical storage cannot be repopulated through stale guest aliases");
done:
	if(region)(void)efi_domain_release_region(domain,region);
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	mm_unref(view);
	mm_pinned_unref(held);
}

static void permission_updates(void){
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	efi_arm64_cpu_state*state=NULL;
	mm_struct*view=NULL;
	uintn_t address=0;
	const uint64_t upper=UINT64_C(0xfffff00000001000);
	uint64_t value=UINT64_C(0x1453a78c20ef961b),copied=0;
	if(!check(domain&&efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&address)==EFI_SUCCESS,
		"allocate object-owned data for live native permission changes"))goto done;
	if(!check(!efi_arm64_cpu_prepare(domain)&&!efi_arm64_cpu_begin(domain,&state),"prepare native permission-update fixture"))goto done;
	view=mm_ref(state->native_mm);
	bool lower=!efi_arm64_native_map_locked(state,address,ARM64_STAGE1_READ|ARM64_STAGE1_WRITE,NULL);
	bool high=!efi_arm64_upper_map_locked(state,upper,address,VM_READ|VM_WRITE);
	efi_arm64_cpu_end(state);
	check(lower&&high&&!mm_copy_to_user(view,address,&value,sizeof(value)),"warm writable lower and upper cached views");
	check(efi_domain_protect_owned(domain,address,1,efi_bs_data,VM_READ)==EFI_SUCCESS,"revoke writes on the actual owned physical source");
	uint8_t level=0;
	table_desc*entry=upper_leaf(view,upper,&level);
	check(mm_copy_to_user(view,address,&value,sizeof(value))==EFAULT&&(!entry||!entry->valid),
		"source protection invalidates both previously writable derived views");
	if(!check(!efi_arm64_cpu_begin(domain,&state),"reenter after source protection update"))goto done;
	lower=efi_arm64_native_map_locked(state,address,ARM64_STAGE1_WRITE,NULL)==EFAULT;
	bool readable=!efi_arm64_native_map_locked(state,address,ARM64_STAGE1_READ,NULL);
	high=!efi_arm64_upper_map_locked(state,upper,address,VM_READ|VM_WRITE);
	efi_arm64_cpu_end(state);
	entry=upper_leaf(view,upper,&level);
	check(lower&&readable&&high&&entry&&entry->valid&&entry->block.unwritable&&
		mm_copy_to_user(view,address,&value,sizeof(value))==EFAULT&&
		!mm_copy_from_user(view,&copied,address,sizeof(copied))&&copied==value,
		"repopulated native views intersect new read-only physical rights");
	check(efi_domain_free_owned(domain,address,1)==EFI_SUCCESS,"return the object page to its owner's conventional pool");
	if(!check(!efi_arm64_cpu_begin(domain,&state),"reenter after conventional write rights are restored"))goto done;
	lower=!efi_arm64_native_map_locked(state,address,ARM64_STAGE1_READ|ARM64_STAGE1_WRITE,NULL);
	high=!efi_arm64_upper_map_locked(state,upper,address,VM_READ|VM_WRITE);
	efi_arm64_cpu_end(state);
	entry=upper_leaf(view,upper,&level);
	check(lower&&high&&entry&&entry->valid&&!entry->block.unwritable&&!mm_copy_to_user(view,address,&value,sizeof(value)),
		"returning to conventional ownership refreshes cached read-only views to writable storage");
done:
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	mm_unref(view);
}

static int conventional_selftest(void){
	passed=failed=0;
	exercise(false);
	exercise(true);
	revocation();
	permission_updates();
	log_info("EFI conventional memory self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_conventional,"efi-conventional","persistent conventional physical memory",conventional_selftest,SELFTEST_DEFAULT);
