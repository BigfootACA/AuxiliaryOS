/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "efi-cpu-arch-test"
#include"../../uefi/providers/cpu-arch/cpu-arch-private.h"
#include"../../uefi/providers/memory-attribute/memory-attribute-private.h"
#include"../../uefi/execution/arm64/cpu-state-private.h"
#include"../../uefi/execution/execution-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<errno.h>

static unsigned passed,failed;
static const efi_guid cpu_guid=EFI_CPU_ARCH_PROTOCOL_GUID;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static bool walk(efi_arm64_cpu_state*state,uint64_t address,uint64_t*descriptor,unsigned*found_level);

/* The firmware's own identity descriptor for address and its level. */
static bool leaf(efi_domain*domain,uint64_t address,uint64_t*descriptor,unsigned*found_level){
	efi_arm64_cpu_state*state;
	if(efi_arm64_cpu_begin(domain,&state))return false;
	bool found=walk(state,address,descriptor,found_level);
	efi_arm64_cpu_end(state);
	return found;
}

/* AttrIndx of the tables as they stand: no firmware entry, no rebuild. */
static int live_attr_index(efi_domain*domain,uint64_t address){
	uint64_t descriptor=0;
	unsigned level=0;
	bool found=false;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	efi_arm64_cpu_state*state=efi_arm64_cpu_find_level(domain,ARM64_STAGE1_EL1);
	if(state){
		mutex_lock_uninterruptible(&state->lock);
		found=walk(state,address,&descriptor,&level);
		mutex_unlock(&state->lock);
	}
	mutex_unlock(&domain->lifecycle_lock);
	return found?(int)((descriptor>>2)&7U):-1;
}

static bool walk(efi_arm64_cpu_state*state,uint64_t address,uint64_t*descriptor,unsigned*found_level){
	bool found=false;
	uint64_t*table=efi_arm64_table_pointer(state,state->root);
	for(unsigned level=0;table&&level<=3;level++){
		unsigned shift=EFI_ARM64_TABLE_PAGE_SHIFT+9U*(3U-level);
		uint64_t entry=__atomic_load_n(table+((address>>shift)&(EFI_ARM64_TABLE_ENTRIES-1)),__ATOMIC_ACQUIRE);
		if(!(entry&EFI_ARM64_TABLE_VALID))break;
		if(level==3||!(entry&EFI_ARM64_TABLE_NEXT)){
			uint64_t mask=~((UINT64_C(1)<<shift)-1)&EFI_ARM64_TABLE_ADDRESS;
			found=(entry&mask)==(address&mask);
			*descriptor=entry;
			*found_level=level;
			break;
		}
		table=efi_arm64_table_pointer(state,entry&EFI_ARM64_TABLE_ADDRESS);
	}
	return found;
}

/* AttrIndx of a page's firmware mapping, or -1 when it is not mapped. */
static int attr_index(efi_domain*domain,uint64_t address){
	uint64_t descriptor=0;
	unsigned level=0;
	if(!leaf(domain,address,&descriptor,&level))return -1;
	return (int)((descriptor>>2)&7U);
}

static bool page_leaf(efi_domain*domain,uint64_t address){
	uint64_t descriptor=0;
	unsigned level=0;
	return leaf(domain,address,&descriptor,&level)&&level==3;
}

static bool device_not_executable(efi_domain*domain,uint64_t address){
	uint64_t descriptor=0;
	unsigned level=0;
	return leaf(domain,address,&descriptor,&level)&&(descriptor&EFI_ARM64_TABLE_PXN)&&(descriptor&EFI_ARM64_TABLE_UXN);
}

static efi_status set_attributes(efi_domain*domain,uintn_t backing,uint64_t base,uint64_t length,uint64_t attributes){
	uint64_t args[]={backing,base,length,attributes};
	return efi_provider_invoke(domain,EFI_PROVIDER_CPU_ARCH,EFI_CPU_ARCH_SET_MEMORY_ATTRIBUTES,args);
}

static efi_status flush(efi_domain*domain,uintn_t backing,uint64_t start,uint64_t length,uint64_t type){
	uint64_t args[]={backing,start,length,type};
	return efi_provider_invoke(domain,EFI_PROVIDER_CPU_ARCH,EFI_CPU_ARCH_FLUSH_DATA_CACHE,args);
}

static bool ram_capabilities(efi_domain*domain,uintn_t address){
	size_t count=4096;
	efi_memory_descriptor*map=malloc(count*sizeof(*map));
	uintn_t key=0;
	bool found=false;
	if(map&&efi_domain_get_memory_map(domain,map,&count,&key)==EFI_SUCCESS)for(size_t i=0;i<count;i++){
		uintn_t start=map[i].physical_start.uintn;
		if(address<start||address-start>=map[i].pages*PAGE_SIZE)continue;
		uint64_t wanted=EFI_MEMORY_UC|EFI_MEMORY_WC|EFI_MEMORY_WT|EFI_MEMORY_WB;
		found=(map[i].attribute&wanted)==wanted;
		break;
	}
	free(map);
	return found;
}

/* The MapKey a loader would pass to ExitBootServices. */
static bool map_key(efi_domain*domain,uintn_t*key){
	size_t count=4096;
	efi_memory_descriptor*map=malloc(count*sizeof(*map));
	bool ok=map&&efi_domain_get_memory_map(domain,map,&count,key)==EFI_SUCCESS;
	free(map);
	return ok;
}

#define BLOCK (UINT64_C(2)*1024*1024)
#define TEST_PAGES (3U*BLOCK/PAGE_SIZE)

static int cpu_arch_selftest(void){
	passed=failed=0;
	efi_domain*domain=efi_domain_create(8,EFI_EXECUTION_EL0),*other=efi_domain_create(4,EFI_EXECUTION_EL0);
	uintn_t memory=0,backing=0,other_backing=0;
	if(!check(domain&&other,"create two Runtimes"))goto done;
	if(!check(!efi_execution_tables_create(domain)&&!efi_execution_tables_create(other)&&
		!efi_arm64_cpu_prepare(domain),"publish tables and firmware identity translation"))goto done;
	if(!check(efi_protocol_first(domain,&cpu_guid,&backing)==EFI_SUCCESS&&
		efi_protocol_first(other,&cpu_guid,&other_backing)==EFI_SUCCESS&&backing!=other_backing,
		"each Runtime publishes its own EFI_CPU_ARCH_PROTOCOL"))goto done;
	efi_cpu_arch_protocol protocol={0};
	check(!mm_copy_from_user(domain->mm,&protocol,backing,sizeof(protocol))&&protocol.flush_data_cache&&
		protocol.set_memory_attributes&&(uintptr_t)protocol.set_memory_attributes!=(uintptr_t)protocol.flush_data_cache&&!protocol.number_of_timers&&
		protocol.dma_buffer_alignment>=16&&!(protocol.dma_buffer_alignment&(protocol.dma_buffer_alignment-1)),
		"the protocol has distinct methods, no timers and a power-of-two DMA alignment");
	uint64_t mair=0;
	check(!efi_arm64_cpu_read(domain,ARM64_STAGE1_MAIR,&mair)&&mair==EFI_ARM64_FIRMWARE_MAIR,
		"firmware MAIR holds write-back, Device-nGnRnE, non-cacheable and write-through");
	if(!check(efi_domain_allocate_pages(domain,allocate_any_pages,efi_bs_data,TEST_PAGES,&memory)==EFI_SUCCESS,
		"allocate three 2 MiB blocks of loader pages"))goto done;
	check(ram_capabilities(domain,memory),"RAM descriptors advertise UC, WC, WT and WB");
	uintn_t page=round_up(memory,BLOCK)+5*PAGE_SIZE,neighbor=page+PAGE_SIZE;
	check(attr_index(domain,page)==0&&!page_leaf(domain,page),"an untouched block maps write-back as one block");

	check(set_attributes(domain,backing,page,PAGE_SIZE,EFI_MEMORY_UC)==EFI_SUCCESS&&live_attr_index(domain,page)==1,
		"SetMemoryAttributes UC is in the live tables when it returns, before any firmware entry");
	check(set_attributes(domain,backing,page,PAGE_SIZE,EFI_MEMORY_WB)==EFI_SUCCESS&&live_attr_index(domain,page)==0,
		"and so is the return to WB");
	efi_memory_attribute_state*attribute=efi_provider_state(domain,EFI_PROVIDER_MEMORY_ATTRIBUTE);
	if(check(attribute&&attribute->backing,"the Runtime publishes the Memory Attribute Protocol")){
		uint64_t args[]={attribute->backing,page,PAGE_SIZE,EFI_MEMORY_RO},descriptor=0;
		check(efi_provider_invoke(domain,EFI_PROVIDER_MEMORY_ATTRIBUTE,EFI_MEMORY_ATTRIBUTE_SET_BITS,args)==EFI_SUCCESS&&
			efi_arm64_cpu_peek_leaf(domain,ARM64_STAGE1_EL1,page,&descriptor)&&(descriptor&EFI_ARM64_TABLE_RO),
			"Memory Attribute Protocol RO is in the live tables when it returns");
		check(efi_provider_invoke(domain,EFI_PROVIDER_MEMORY_ATTRIBUTE,EFI_MEMORY_ATTRIBUTE_CLEAR_BITS,args)==EFI_SUCCESS&&
			efi_arm64_cpu_peek_leaf(domain,ARM64_STAGE1_EL1,page,&descriptor)&&!(descriptor&EFI_ARM64_TABLE_RO),
			"and so is clearing it");
	}
	check(set_attributes(domain,backing,page,PAGE_SIZE,EFI_MEMORY_WC)==EFI_SUCCESS,"SetMemoryAttributes WC on one owned page");
	check(page_leaf(domain,page)&&attr_index(domain,page)==2,"the page splits out of its block as Normal non-cacheable");
	check(attr_index(domain,neighbor)==0,"its neighbor stays write-back");
	check(set_attributes(domain,backing,page,PAGE_SIZE,EFI_MEMORY_UC)==EFI_SUCCESS&&attr_index(domain,page)==1&&
		device_not_executable(domain,page),"UC maps Device-nGnRnE and never executable");
	check(set_attributes(domain,backing,page,PAGE_SIZE,EFI_MEMORY_WT)==EFI_SUCCESS&&attr_index(domain,page)==3,"WT maps write-through");
	check(set_attributes(domain,backing,page,PAGE_SIZE,EFI_MEMORY_WB)==EFI_SUCCESS&&attr_index(domain,page)==0,"WB returns to write-back");

	uint64_t attributes=0;
	check(set_attributes(domain,backing,neighbor,PAGE_SIZE,EFI_MEMORY_WC|EFI_MEMORY_XP)==EFI_SUCCESS&&attr_index(domain,neighbor)==2&&
		efi_domain_get_memory_attributes(domain,neighbor,PAGE_SIZE,&attributes)==EFI_SUCCESS&&(attributes&EFI_MEMORY_XP),
		"a memory type with access bits also replaces the protection");
	check(set_attributes(domain,backing,page,PAGE_SIZE,0)==EFI_INVALID_PARAMETER&&
		set_attributes(domain,backing,page,0,EFI_MEMORY_UC)==EFI_INVALID_PARAMETER,"empty attributes and length are invalid");
	check(set_attributes(domain,backing,page,PAGE_SIZE,EFI_MEMORY_UC|EFI_MEMORY_WC)==EFI_UNSUPPORTED&&
		set_attributes(domain,backing,page,PAGE_SIZE,EFI_MEMORY_UCE)==EFI_UNSUPPORTED&&
		set_attributes(domain,backing,page,PAGE_SIZE,EFI_MEMORY_RUNTIME)==EFI_UNSUPPORTED,"several or unknown types are unsupported");
	check(set_attributes(domain,backing,page+1,PAGE_SIZE,EFI_MEMORY_UC)==EFI_UNSUPPORTED,"unaligned ranges are unsupported");
	check(set_attributes(domain,backing,backing,PAGE_SIZE,EFI_MEMORY_UC)!=EFI_SUCCESS,"the protocol's own backing is not the loader's to retype");
	check(set_attributes(domain,other_backing,page,PAGE_SIZE,EFI_MEMORY_UC)==EFI_INVALID_PARAMETER,"another Runtime's This is rejected");
	check(attr_index(domain,page)==0,"refused calls leave the memory type");

	check(flush(domain,backing,page,PAGE_SIZE,efi_cpu_flush_type_write_back)==EFI_SUCCESS&&
		flush(domain,backing,page+3,PAGE_SIZE-7,efi_cpu_flush_type_invalidate)==EFI_SUCCESS&&
		flush(domain,backing,page,3*PAGE_SIZE,efi_cpu_flush_type_write_back_invalidate)==EFI_SUCCESS&&
		flush(domain,backing,page,0,efi_cpu_flush_type_invalidate)==EFI_SUCCESS,"FlushDataCache maintains owned memory of every flush type");
	check(flush(domain,backing,page,PAGE_SIZE,efi_cpu_max_flush_type)==EFI_UNSUPPORTED,"unknown flush types are unsupported");
	check(flush(domain,backing,0x1000,PAGE_SIZE,efi_cpu_flush_type_write_back)==EFI_INVALID_PARAMETER,"memory outside the Runtime is refused");
	uint64_t args[]={backing,0,0,0};
	check(efi_provider_invoke(domain,EFI_PROVIDER_CPU_ARCH,EFI_CPU_ARCH_ENABLE_INTERRUPT,args)==EFI_UNSUPPORTED&&
		efi_provider_invoke(domain,EFI_PROVIDER_CPU_ARCH,EFI_CPU_ARCH_GET_TIMER_VALUE,args)==EFI_UNSUPPORTED,
		"interrupts and timers stay with the host");

	/* Hints are bounded, and pages that went back to write-back free them. */
	efi_status status=EFI_SUCCESS;
	unsigned retyped=0;
	uintn_t sparse=round_up(memory,BLOCK)+BLOCK;
	for(unsigned i=0;status==EFI_SUCCESS&&i<=EFI_DOMAIN_CACHE_HINTS;i++)
		if((status=set_attributes(domain,backing,sparse+2*i*PAGE_SIZE,PAGE_SIZE,EFI_MEMORY_WC))==EFI_SUCCESS)retyped++;
	check(status==EFI_OUT_OF_RESOURCES&&retyped>=EFI_DOMAIN_CACHE_HINTS-2,"disjoint retyped ranges are bounded");
	for(unsigned i=0;i<retyped;i++)(void)set_attributes(domain,backing,sparse+2*i*PAGE_SIZE,PAGE_SIZE,EFI_MEMORY_WB);
	(void)set_attributes(domain,backing,neighbor,PAGE_SIZE,EFI_MEMORY_WB);
	check(set_attributes(domain,backing,page,PAGE_SIZE,EFI_MEMORY_UC)==EFI_SUCCESS,"ranges back at write-back stop counting");

	uintn_t key=0;
	uint64_t generation=__atomic_load_n(&domain->memory_generation,__ATOMIC_ACQUIRE);
	check(map_key(domain,&key),"read the memory map and its key as a loader before ExitBootServices");
	check(set_attributes(domain,backing,neighbor,PAGE_SIZE,EFI_MEMORY_WC)==EFI_SUCCESS&&attr_index(domain,neighbor)==2,
		"retype a second page before handoff");
	check(efi_domain_map_key_current(domain,key)&&__atomic_load_n(&domain->memory_generation,__ATOMIC_ACQUIRE)==generation,
		"retyping a buffer keeps the MapKey and the VM map generation");
	check(efi_domain_update_memory_attributes(domain,neighbor,PAGE_SIZE,EFI_MEMORY_RO,EFI_MEMORY_ATTRIBUTE_SET)==EFI_SUCCESS&&
		flush(domain,backing,page,2*PAGE_SIZE,efi_cpu_flush_type_write_back_invalidate)==EFI_SUCCESS,
		"FlushDataCache maintains an owned range of mixed protections");
	(void)efi_domain_update_memory_attributes(domain,neighbor,PAGE_SIZE,EFI_MEMORY_RO,EFI_MEMORY_ATTRIBUTE_CLEAR);
	check(map_key(domain,&key),"read the key once more after the permission change");
	generation=__atomic_load_n(&domain->memory_generation,__ATOMIC_ACQUIRE);
	efi_domain_reset_memory_cache(domain);
	check(efi_domain_map_key_current(domain,key)&&__atomic_load_n(&domain->memory_generation,__ATOMIC_ACQUIRE)==generation,
		"the ExitBootServices reset keeps the MapKey the loader passed");
	check(attr_index(domain,page)==0&&attr_index(domain,neighbor)==0&&!domain->cache_hint_count,
		"ExitBootServices returns every retyped page to write-back");
	check(efi_domain_free_pages(domain,memory,TEST_PAGES)==EFI_SUCCESS,"free the retyped pages");
	uintn_t again=page;
	check(efi_domain_allocate_pages(domain,allocate_address,efi_bs_data,1,&again)==EFI_SUCCESS&&again==page&&
		attr_index(domain,page)==0,"a freed and reallocated page is write-back again");
	if(again==page)(void)efi_domain_free_pages(domain,page,1);
	memory=0;
done:
	if(domain){
		if(memory)(void)efi_domain_free_pages(domain,memory,TEST_PAGES);
		check(!efi_domain_destroy(domain),"destroy the Runtime");
	}
	if(other)(void)efi_domain_destroy(other);
	efi_domain_unref(other);
	efi_domain_unref(domain);
	log_info("EFI CPU arch self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_cpu_arch,"efi-cpu-arch","EFI CPU architectural protocol memory types and cache maintenance",cpu_arch_selftest,SELFTEST_DEFAULT);
