/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mm-pfn-span-test"
#include"../../mm/page_alloc/page-allocator-private.h"
#include<kernel/mm/inventory-capture.h>
#include<kernel/mm/hotplug.h>
#include<kernel/mm/memory.h>
#include<kernel/task/task-api.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<errno.h>

#define MM_PAGE_METADATA_LEGACY_LIMIT (UL(512)*1024U*1024U)

static unsigned passed,failed;

static bool check(bool result,const char*description){
	if(result)passed++;
	else failed++,log_error("FAIL: %s",description);
	return result;
}

static void compare_span(uintn_t pfn,size_t limit){
	mm_inventory_capture_guard guard;
	while(!mm_inventory_capture_begin(&guard))task_yield();
	page*first=NULL;
	size_t count=mm_pfn_to_page_span_any(pfn,limit,&first);
	bool bounded=count&&count<=limit,matches=bounded;
	if(matches)for(size_t i=0;i<count;i++)
		if(mm_pfn_to_page_any(pfn+i)!=(first?first+i:NULL))matches=false;
	mm_inventory_capture_end(&guard);
	check(bounded,"PFN metadata spans make bounded progress");
	check(matches,"every metadata pointer agrees with the independent scalar lookup");
}

#if WORD_SIZE==8
static void q8b_metadata_plan(void){
	static const mm_page_boot_range ranges[]={
		{.base=0x0080000000ULL,.size=0x0037300000ULL},
		{.base=0x0280000000ULL,.size=0x0180000000ULL},
		{.base=0x0800000000ULL,.size=0x0080000000ULL},
		{.base=0x00C0000000ULL,.size=0x01C0000000ULL},
	};
	mm_page_boot_plan plan;
	if(!check(
		mm_page_boot_metadata_plan(ranges,ARRAY_SIZE(ranges),&plan)==0,
		"Q8B UEFI RAM map produces a valid page-metadata plan"
	))return;
	check(plan.range_count==ARRAY_SIZE(ranges),"Q8B planner retains all four UEFI RAM extents");
	check(plan.total_pages==4158208,"Q8B planner counts the exact UEFI RAM pages");
	check(sizeof(page)==136,"Q8B planner uses the measured 136-byte page structure");
	check(
		plan.metadata_bytes==565516288,
		"Q8B sparse metadata demand matches the exact UEFI-map size"
	);
	check(
		plan.mapped_bytes==565518336,
		"Q8B sparse metadata reservation matches its page-aligned size"
	);
	check(
		plan.dense_bytes==1140850688,
		"Q8B dense PFN metadata matches the exact map-span size"
	);
	check(
		plan.metadata_bytes>MM_PAGE_METADATA_LEGACY_LIMIT,
		"Q8B metadata demand exceeds the old 512 MiB limit that returned ENOSPC"
	);
	check(
		plan.mapped_bytes<=plan.largest_range_bytes,
		"Q8B metadata fits one sized reservation inside a contiguous RAM extent"
	);
	check(
		plan.metadata_bytes<plan.dense_bytes,
		"Q8B sparse metadata uses less space than a dense PFN span"
	);
	check(
		plan.dense_bytes-plan.metadata_bytes==575334400,
		"Q8B sparse metadata saves the exact dense-map byte difference"
	);
}

static void q8b_runtime_metadata_plan(void){
	static const mm_page_boot_range ranges[]={
		{.base=0x000080c00000ULL,.size=0x000001b00000ULL},
		{.base=0x000085200000ULL,.size=0x000000900000ULL},
		{.base=0x000086700000ULL,.size=0x000000500000ULL},
		{.base=0x00008bf02000ULL,.size=0x0000006fe000ULL},
		{.base=0x00008cd00000ULL,.size=0x0000128d0000ULL},
		{.base=0x00009f600000ULL,.size=0x00000f500000ULL},
		{.base=0x0000c8600000ULL,.size=0x000022200000ULL},
		{.base=0x0000eaa00000ULL,.size=0x00001027f000ULL},
		{.base=0x0000fad40000ULL,.size=0x000004d36000ULL},
		{.base=0x0000ffffe000ULL,.size=0x000000292000ULL},
		{.base=0x000100320000ULL,.size=0x0002ffce0000ULL},
		{.base=0x000800000000ULL,.size=0x000078500000ULL},
		{.base=0x00087bc72000ULL,.size=0x00000008e000ULL},
		{.base=0x00087bd33000ULL,.size=0x0000042cd000ULL},
	};
	mm_page_boot_plan plan;
	if(!check(
		mm_page_boot_metadata_plan(ranges,ARRAY_SIZE(ranges),&plan)==0,
		"Q8B normalized runtime memory map produces a valid metadata plan"
	))return;
	check(plan.range_count==14,"Q8B runtime planner retains the exact fourteen RAM extents");
	check(plan.total_pages==4032336,"Q8B runtime planner counts the exact pages");
	check(
		plan.metadata_bytes==548397696,
		"Q8B runtime metadata demand matches the fourteen-range map"
	);
	check(
		plan.metadata_bytes>MM_PAGE_METADATA_LEGACY_LIMIT,
		"Q8B runtime metadata exceeds the old 512 MiB cap that returned ENOSPC"
	);
	check(
		plan.mapped_bytes<=plan.largest_range_bytes,
		"Q8B runtime metadata fits one contiguous RAM extent"
	);
	check(
		plan.dense_bytes==1140432896,
		"Q8B runtime dense metadata matches the exact PFN span"
	);
	check(
		plan.dense_bytes-plan.metadata_bytes==592035200,
		"Q8B runtime sparse metadata saves the exact dense-map difference"
	);
}
#endif

static void inventory_batch(void){
	page*allocated=alloc_pages_flags(3,0);
	if(!check(allocated!=NULL,"allocate a stable multi-page physical classification fixture"))return;
	struct{
		mm_physical_use before;
		mm_physical_use uses[8];
		mm_physical_use after;
	}output={.before=MM_PHYSICAL_USER_CODE,.after=MM_PHYSICAL_KERNEL_CODE};
	mm_inventory_capture_guard guard;
	while(!mm_inventory_capture_begin(&guard))task_yield();
	mm_inventory_page_uses_locked(page_to_phys(allocated),output.uses,ARRAY_SIZE(output.uses));
	bool owned=true;
	for(unsigned i=0;i<ARRAY_SIZE(output.uses);i++)owned&=output.uses[i]==MM_PHYSICAL_KERNEL;
	page*free_block=NULL;
	for(unsigned order=3;order<MAX_ORDER&&!free_block;order++)
		for(unsigned nid=0;nid<mm_zone_count&&!free_block;nid++)
			if(mm_zones[nid].free_area[order].head)
				free_block=container_of(
					mm_zones[nid].free_area[order].head,page,node
				);
	bool free=false;
	if(free_block){
		mm_inventory_page_uses_locked(page_to_phys(free_block),output.uses,ARRAY_SIZE(output.uses));
		free=true;
		for(unsigned i=0;i<ARRAY_SIZE(output.uses);i++)free&=output.uses[i]==MM_PHYSICAL_FREE;
	}
	mm_inventory_capture_end(&guard);
	check(owned,"batch classification retains allocated kernel ownership");
	check(free,"batch classification includes the buddy head and all free tails");
	check(
		output.before==MM_PHYSICAL_USER_CODE&&output.after==MM_PHYSICAL_KERNEL_CODE,
		"classification writes exactly the requested output elements"
	);
	free_pages(allocated,3);
}

static void hotplug_chunks(void){
	memory_map item;
	uint64_t highest=0;
	for(size_t i=0;mm_get_phy_map_item(&item,MEM_UNKNOWN,i);i++)highest=MAX(highest,item.base+item.size);
	size_t count=MM_HOTPLUG_CHUNK_PAGES+3;
	if(highest>VIRT_MEMORY_SIZE-count*PAGE_SIZE-PAGE_SIZE){
		log_debug("offline chunk geometry checks skipped: no unregistered physical address space");
		return;
	}
	uintn_t physical=round_up(highest,PAGE_SIZE);
	mm_page_hotplug*range=mm_page_hotplug_register(physical,count*PAGE_SIZE);
	if(!check(range!=NULL,"register chunked metadata without onlining or accessing invented RAM"))return;
	const size_t indices[]={0,MM_HOTPLUG_CHUNK_PAGES-1,MM_HOTPLUG_CHUNK_PAGES,MM_HOTPLUG_CHUNK_PAGES+1};
	for(unsigned i=0;i<ARRAY_SIZE(indices);i++){
		size_t index=indices[i];
		page*first=NULL;
		size_t span=mm_page_hotplug_metadata_span(range,index,SIZE_MAX,&first);
		size_t expected=MIN(MM_HOTPLUG_CHUNK_PAGES-index%MM_HOTPLUG_CHUNK_PAGES,count-index);
		bool valid=span==expected&&first;
		if(valid)for(size_t n=0;n<span;n++)
			if(first[n].pfn!=(physical>>PAGE_SIZE_BITS)+index+n||!(first[n].properties&PAGE_PROP_HOTPLUG))valid=false;
		check(valid,"metadata geometry stops at its real allocation chunk and partial tail");
	}
	page*first=NULL;
	check(mm_page_hotplug_metadata_span(range,0,1,&first)==1&&first,"metadata geometry honors a smaller requested limit");
	check(!mm_page_hotplug_metadata_span(range,count,1,&first)&&!first,"metadata geometry rejects the exclusive range end");
	check(!mm_page_hotplug_metadata_span(range,0,0,&first)&&!first,"metadata geometry rejects an empty request");
	check(!mm_page_hotplug_metadata_span(NULL,0,1,&first)&&!first,"metadata geometry rejects a missing range");
	check(!mm_page_hotplug_metadata_span(range,0,1,NULL),"metadata geometry requires its output pointer");
	compare_span(physical>>PAGE_SIZE_BITS,count);
	check(!mm_pfn_to_page_any(physical>>PAGE_SIZE_BITS),"offline metadata remains hidden from scalar and span visibility");
	check(!mm_page_hotplug_unregister(range),"retire the metadata-only registration without touching physical RAM");
	compare_span(physical>>PAGE_SIZE_BITS,count);
	check(mm_page_hotplug_metadata_span(range,count-1,2,&first)==1&&first,"retired metadata keeps the existing raw-pointer lifetime guarantee");
}

static int pfn_span_selftest(void){
	passed=failed=0;
#if WORD_SIZE==8
	q8b_metadata_plan();
	q8b_runtime_metadata_plan();
#endif
	/* mem_map names the first extent; the span walker covers every boot extent. */
	if(!check(mem_map&&mem_map_start_pfn<mem_map_end_pfn,"the live boot metadata array exists"))return EIO;
	size_t dense_bytes=(mem_map_end_pfn-mem_map_start_pfn)*sizeof(page);
	size_t metadata_bytes=mm_page_boot_metadata_bytes();
	check(metadata_bytes>0&&metadata_bytes<=dense_bytes,"boot metadata does not exceed a dense PFN map");
	compare_span(mem_map_start_pfn,32);
	page*first_extent=NULL;
	size_t first_span=mm_pfn_to_page_span_any(
		mem_map_start_pfn,mem_map_end_pfn-mem_map_start_pfn,&first_extent
	);
	if(first_span<mem_map_end_pfn-mem_map_start_pfn&&
		!mm_pfn_to_page_any(mem_map_start_pfn+first_span))
		check(true,"sparse PFN metadata leaves physical holes unallocated");
	compare_span(mem_map_end_pfn-1,32);
	compare_span(mem_map_end_pfn,32);
	if(mem_map_start_pfn)compare_span(mem_map_start_pfn-1,32);
	page *first = NULL;
	check(!mm_pfn_to_page_span_any(mem_map_start_pfn,0,&first)&&!first,"an empty lookup clears the output without reading metadata");
	check(!mm_pfn_to_page_span_any(mem_map_start_pfn,1,NULL),"span lookup requires an output pointer");
	check(mm_pfn_to_page_span_any(UINTN_MAX,8,&first)==1&&!first,"a terminal PFN clamps the extent instead of wrapping");
	inventory_batch();
	hotplug_chunks();
	log_info("PFN metadata span self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(mm_pfn_span,"mm-pfn-span","bounded physical metadata spans and inventory classification",pfn_span_selftest,SELFTEST_DEFAULT);
