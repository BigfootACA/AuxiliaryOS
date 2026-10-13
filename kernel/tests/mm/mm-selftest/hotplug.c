/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "mm-selftest-private.h"

void test_hotplug_metadata(void){
	mm_page_hotplug*range,*overlap;
	memory_map item;
	uint64_t highest=0,candidate;
	size_t index;
	for(index=0;mm_get_phy_map_item(&item,MEM_UNKNOWN,index);index++)
		if(item.base+item.size>highest)highest=item.base+item.size;
	if(highest>VIRT_MEMORY_SIZE-PAGE_SIZE)return;
	candidate=round_up(highest,PAGE_SIZE);
	errno=0;
	range=mm_page_hotplug_register((uintn_t)candidate,PAGE_SIZE);
	check(range!=NULL,"hotplug registers metadata outside the boot map");
	if(!range)return;
	check(pfn_to_page((uintn_t)candidate>>PAGE_SIZE_BITS)==NULL,"offline hotplug metadata is hidden from PFN lookup");
	errno=0;
	overlap=mm_page_hotplug_register((uintn_t)candidate,PAGE_SIZE);
	check(!overlap&&errno==EEXIST,"hotplug rejects overlapping metadata extents");
	check(mm_page_hotplug_unregister(range)==0,"hotplug unregisters an offline metadata extent");
	check(pfn_to_page((uintn_t)candidate>>PAGE_SIZE_BITS)==NULL,"unregistered hotplug metadata stays hidden");
}
