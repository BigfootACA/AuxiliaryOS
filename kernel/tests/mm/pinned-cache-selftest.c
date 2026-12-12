/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "pinned-cache-test"
#include<defines.h>
#include<errno.h>
#include<kernel/mm/pinned.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/page.h>
#include<kernel/mm/inventory.h>
#include<kernel/task/handoff.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<mmu.h>

#if defined(HAVE_cpu_context_aarch64)
#include<arch/arm64/mmu-upper.h>
#include<platform.h>
#include<reference/current_el.h>
#include<reference/ttbr.h>
#include<reference/tcr.h>
#include<reference/sctlr.h>

#define CACHE_ORDINARY_ADDRESS UINT64_C(0x5000000)

static unsigned passed,failed;
static spinlock hardware_lock=spinlock_initiator;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static bool mapped(mmu_table*root,uintn_t address){
	uint8_t level=0;
	table_desc*entry=mmu_lookup_map_in(root,address,&level);
	return entry&&entry->valid&&level==MMU_LAST_LEVEL;
}

static uint64_t translate(uintn_t address,bool write){
	uint64_t result;
	if(write)__asm__ volatile("at s1e0w,%0; isb"::"r"(address):"memory");
	else __asm__ volatile("at s1e0r,%0; isb"::"r"(address):"memory");
	__asm__ volatile("mrs %0,par_el1":"=r"(result));
	return result;
}

static bool hardware_address(uintn_t address,uintn_t physical,bool write){
	uint64_t result=translate(address,write);
	return !(result&1)&&(result&UINT64_C(0x0000fffffffff000))==physical;
}

static void hardware_invalidation(
	mm_struct*view,arm64_mmu_upper_space*upper,mm_pinned_region*memory,
	uintn_t first,uintn_t second,uintn_t upper_first,uintn_t upper_second
){
	bool results[7]={0};
	uintn_t physical=mm_pinned_phys(memory);
	uintn_t flags=spinlock_lock_irqsave(&hardware_lock);
	ttbr_data lower=arm_read_ttbr0_el1(),higher=arm_read_ttbr1_el1();
	tcr_data control=arm_read_tcr_el1();
	arch_mmu_activate(view->root);
	results[0]=hardware_address(first,physical,false)&&hardware_address(second,physical+PAGE_SIZE,true);
	results[1]=hardware_address(upper_first,physical,false)&&hardware_address(upper_second,physical+PAGE_SIZE,true);
	results[2]=!mm_invalidate_pinned_cache(view)&&(translate(first,false)&1)&&(translate(second,true)&1);
	results[3]=hardware_address(CACHE_ORDINARY_ADDRESS,physical+PAGE_SIZE,true);
	results[4]=hardware_address(upper_first,physical,false)&&hardware_address(upper_second,physical+PAGE_SIZE,true);
	results[5]=!arm64_mmu_upper_invalidate(upper)&&(translate(upper_first,false)&1)&&(translate(upper_second,true)&1);
	results[6]=hardware_address(CACHE_ORDINARY_ADDRESS,physical+PAGE_SIZE,true)&&(translate(VIRT_KERNEL_START,false)&1);
	arm_write_ttbr0_el1(lower);
	arm_write_ttbr1_el1(higher);
	arm_write_tcr_el1(control);
	arm_inv_tlb_el1();
	spinlock_unlock_irqrestore(&hardware_lock,flags);
	check(results[0],"actual hardware translations warm both lower cache branches");
	check(results[1],"actual hardware translations warm both upper cache branches");
	check(results[2],"completed lower invalidation removes actual cached hardware translations");
	check(results[3],"lower cache retirement preserves an ordinary pinned VMA in the same root");
	check(results[4],"lower retirement preserves independently owned upper translations");
	check(results[5],"completed upper invalidation removes both actual upper hardware translations");
	check(results[6],"batched retirement preserves ordinary data and hierarchical kernel protection");
}

static int pinned_cache_selftest(void){
	const uintn_t source_address=0x200000,first=0x1000000,second=0x3000000;
	const uintn_t upper_first=UINT64_C(0xfffff00001000000),upper_second=UINT64_C(0xfffff00003000000);
	mm_struct*source=mm_new(),*view=mm_new();
	mm_pinned_region*memory=mm_pinned_alloc(1);
	arm64_mmu_upper_space*upper=NULL;
	sched_handoff*handoff=NULL;
	passed=failed=0;
	if(!check(source&&view&&memory,"prepare independent source and cached address spaces"))goto done;
	uint32_t*words=mm_pinned_data(memory);
	words[0]=0x12345678;
	words[PAGE_SIZE/sizeof(*words)]=0xabcdef12;
	if(!check(!mm_map_pinned(source,source_address,memory,0,2*PAGE_SIZE,VM_READ|VM_WRITE|VM_EXEC),"publish the real physical owner mappings"))goto done;
	if(!check(!mm_map_pinned_cached_page(view,first,memory,0,VM_READ|VM_EXEC),"map the first cached executable translation"))goto done;
	if(!check(!mm_map_pinned_cached_page(view,second,memory,PAGE_SIZE,VM_READ|VM_WRITE),"warm a different leaf-table branch"))goto done;
	if(!check(
		!mm_map_pinned(view,CACHE_ORDINARY_ADDRESS,memory,PAGE_SIZE,PAGE_SIZE,VM_READ|VM_WRITE),
		"install an ordinary mapping alongside the derived cache"
	))goto done;
	check(mm_map_pinned_cached_page(view,first,memory,0,VM_READ)==EEXIST,"an active cache slot cannot be silently replaced");
	upper=arm64_mmu_upper_create(view->root);
	if(!check(upper!=NULL,"prepare an isolated upper translation cache"))goto done;
	memory_map_flags code_flags={.num=MEM_FLAG_ROX},data_flags={.num=MEM_FLAG_RW};
	if(!check(!arm64_mmu_upper_map_page(upper,upper_first,mm_pinned_phys(memory),MEM_USER_CODE,code_flags),"warm an upper executable leaf"))goto done;
	if(!check(
		!arm64_mmu_upper_map_page(upper,upper_second,mm_pinned_phys(memory)+PAGE_SIZE,MEM_USER,data_flags),
		"warm an independent upper data leaf"
	))goto done;
	hardware_invalidation(view,upper,memory,first,second,upper_first,upper_second);
	if(!check(
		!mm_map_pinned_cached_page(view,first,memory,0,VM_READ|VM_EXEC)&&
		!mm_map_pinned_cached_page(view,second,memory,PAGE_SIZE,VM_READ|VM_WRITE)&&
		!arm64_mmu_upper_map_page(upper,upper_first,mm_pinned_phys(memory),MEM_USER_CODE,code_flags)&&
		!arm64_mmu_upper_map_page(upper,upper_second,mm_pinned_phys(memory)+PAGE_SIZE,MEM_USER,data_flags),
		"reuse the exact retired leaf tables after actual hardware retirement"
	))goto done;
	mmu_table*upper_root=arm64_mmu_upper_root_for(view->root);
	uint8_t kernel_level=0;
	table_desc*kernel_code=mmu_lookup_map_in(upper_root,(uintn_t)pinned_cache_selftest,&kernel_level);
	uint64_t kernel_entry=kernel_code?kernel_code->value:0;
	handoff=sched_handoff_prepare();
	if(!check(handoff!=NULL,"prepare stable physical-inventory observation"))goto done;
	if(!check(!sched_handoff_begin(handoff,selftest_wait_budget())&&!sched_handoff_freeze(handoff,selftest_wait_budget()),"freeze unrelated allocation producers")){
		// which task kept the freeze from completing, and why
		sched_handoff_info info={0};
		if(!sched_handoff_query(handoff,&info)){
			task*blocking=task_find_get(info.blocking_task);
			log_error("freeze blocked by task %d (%s), reason %d, %zu of %zu frozen",
				(int)info.blocking_task,blocking&&blocking->name?blocking->name:"?",
				(int)info.blocking_reason,info.frozen,info.participants);
			if(blocking)task_put(blocking);
		}
		goto done;
	}
	uint64_t version=0;
	size_t free_before=mm_page_free_count();
	size_t rss_high_water=view->hiwater_rss;
	if(!check(mm_inventory_read_begin(&version),"capture the warmed cache's physical inventory key"))goto done;
	bool retired=true,reused=true,protected=true,content=true,upper_retired=true,upper_reused=true;
	for(unsigned cycle=0;cycle<32;cycle++){
		if(mm_invalidate_pinned_cache(view)){
			retired=false;
			break;
		}
		retired&=!mapped(view->root,first)&&!mapped(view->root,second)&&mapped(view->root,CACHE_ORDINARY_ADDRESS)&&mm_mapped_pages(view)==1;
		if(arm64_mmu_upper_invalidate(upper)){
			upper_retired=false;
			break;
		}
		upper_retired&=!mapped(upper_root,upper_first)&&!mapped(upper_root,upper_second);
		uint32_t value=0;
		protected&=mm_copy_from_user(view,&value,first,sizeof(value))==EFAULT;
		protected&=mm_copy_to_user(view,second,&value,sizeof(value))==EFAULT;
		size_t executable=(cycle&1U)*PAGE_SIZE,writable=PAGE_SIZE-executable;
		if(
			mm_map_pinned_cached_page(view,first,memory,executable,VM_READ|VM_EXEC)||
			mm_map_pinned_cached_page(view,second,memory,writable,VM_READ|VM_WRITE)
		){
			reused=false;
			break;
		}
		if(
			arm64_mmu_upper_map_page(upper,upper_first,mm_pinned_phys(memory)+executable,MEM_USER_CODE,code_flags)||
			arm64_mmu_upper_map_page(upper,upper_second,mm_pinned_phys(memory)+writable,MEM_USER,data_flags)
		){
			upper_reused=false;
			break;
		}
		value=0;
		content&=!mm_copy_from_user(view,&value,first,sizeof(value))&&value==words[executable/sizeof(*words)];
		value=0xcafe0000U+cycle;
		protected&=mm_copy_to_user(view,first,&value,sizeof(value))==EFAULT;
		content&=!mm_copy_to_user(view,second,&value,sizeof(value))&&words[writable/sizeof(*words)]==value;
	}
	check(retired,"invalidation retires every hardware leaf while retaining reusable table branches");
	check(view->hiwater_rss>=rss_high_water,
		"pinned-cache retirement retains RSS high-water accounting");
	check(reused&&mm_mapped_pages(view)==3,"repeated cache generations reuse both mapped slots and preserve ordinary data");
	check(upper_retired&&upper_reused,"upper invalidation retires and reuses owned leaves without freeing table backing");
	check(kernel_entry&&kernel_code->value==kernel_entry,"upper cache invalidation preserves shared kernel instructions");
	check(protected,"inactive and executable-only cache views cannot be written or repopulated by user copies");
	check(content,"changing cached physical translations preserves actual contents and write permissions");
	check(mm_page_free_count()==free_before,"warmed invalidation and remapping allocate and release no physical frames");
	check(mm_inventory_snapshot_valid(version),"redundant physical aliases preserve the accepted physical inventory key");
	page*temporary=alloc_pages_flags(0,0);
	if(check(temporary!=NULL,"allocate a real physical frame during the controlled observation"))free_page(temporary);
	check(!mm_inventory_snapshot_valid(version),"a real allocation/free round trip invalidates the old key even when the map is restored");
	check(mm_inventory_read_begin(&version),"capture a key before changing physical execute classification");
	check(!mm_protect_area(source,source_address,2*PAGE_SIZE,VM_READ|VM_WRITE),"remove original execute permissions while retaining a live derived code alias");
	check(!mm_inventory_snapshot_valid(version),"removing the last executable mapping of the data-view page changes the physical key");
	mm_physical_use uses[2];
	mm_inventory_page_uses(mm_pinned_phys(memory),uses,ARRAY_SIZE(uses));
	check(uses[0]==MM_PHYSICAL_USER_DATA&&uses[1]==MM_PHYSICAL_USER_CODE,"physical types reflect the remaining real PTE permissions");
	check(mm_inventory_read_begin(&version),"capture the remaining executable alias generation");
	check(!mm_invalidate_pinned_cache(view),"retire the lower executable alias without releasing its cached backing");
	check(mm_inventory_snapshot_valid(version),"the upper executable alias retains the existing physical classification");
	check(!arm64_mmu_upper_invalidate(upper),"retire the final upper executable alias while keeping private tables");
	check(!mm_inventory_snapshot_valid(version),"retiring the final executable alias still invalidates the physical inventory");
	mm_inventory_page_uses(mm_pinned_phys(memory),uses,ARRAY_SIZE(uses));
	check(uses[0]==MM_PHYSICAL_USER_DATA&&uses[1]==MM_PHYSICAL_USER_DATA,"cached inactive metadata does not invent executable physical mappings");
	free_before=mm_page_free_count();
	arm64_mmu_upper_destroy(upper);
	upper=NULL;
	mm_unref(view);
	view=NULL;
	check(mm_page_free_count()>free_before,"address-space destruction releases retained empty page tables");
	uint32_t value=0;
	check(!mm_copy_from_user(source,&value,source_address,sizeof(value))&&value==words[0],"destroying the derived cache preserves its independent source owner");
done:
	if(handoff){
		(void)sched_handoff_cancel(handoff);
		check(!sched_handoff_destroy(handoff),"release the cache test's machine reservation");
	}
	arm64_mmu_upper_destroy(upper);
	mm_unref(view);
	mm_unref(source);
	mm_pinned_unref(memory);
	log_info("pinned cache self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
#else
static int pinned_cache_selftest(void){
	return ENOTSUP;
}
#endif

REGISTER_DRIVER_SELFTEST(pinned_cache,"pinned-cache","reusable pinned translations and physical inventory",pinned_cache_selftest,SELFTEST_ALLOW_ENOTSUP);
