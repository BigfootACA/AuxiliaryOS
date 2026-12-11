/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "mm-selftest-private.h"
#include "../../../mm/page_alloc/page-allocator-private.h"

static bool hotplug_test_phys(uintn_t*phys){
	memory_map item;
	uintn_t candidate;
	size_t count;

	if(!phys||VIRT_MEMORY_SIZE<PAGE_SIZE)return false;
	candidate=round_down(VIRT_MEMORY_SIZE-PAGE_SIZE,PAGE_SIZE);
	count=mm_get_phy_map_count();
	for(size_t index=count;index>0;index--){
		uintn_t end;

		if(!mm_get_phy_map_item(&item,MEM_UNKNOWN,index-1))return false;
		if(item.size>UINTN_MAX-item.base)return false;
		end=item.base+item.size;
		if(candidate>=end)break;
		if(item.base>=candidate+PAGE_SIZE)continue;
		candidate=round_down(item.base,PAGE_SIZE);
		if(candidate<PAGE_SIZE)return false;
		candidate-=PAGE_SIZE;
	}
	if(mm_phy_range_conflicts(candidate,PAGE_SIZE))return false;
	*phys=candidate;
	return true;
}

void test_hotplug_metadata(void){
	mm_page_hotplug*range,*overlap;
	uintn_t candidate,start_pfn;
	bool have_phys;
	int offline;

	check(!mm_page_hotplug_registered(),"boot memory metadata is not a hotplug registration");
	have_phys=hotplug_test_phys(&candidate);
	check(have_phys,"hotplug fixture finds an unused physical page");
	if(!have_phys)return;
	errno=0;
	range=mm_page_hotplug_register(candidate,PAGE_SIZE);
	check(range!=NULL,"hotplug registers metadata outside the boot map");
	if(!range)return;
	check(mm_page_hotplug_registered(),"registered memory enables hotplug allocation retry");
	check(
		pfn_to_page(candidate>>PAGE_SIZE_BITS)==NULL,
		"offline hotplug metadata is hidden from PFN lookup"
	);
	errno=0;
	overlap=mm_page_hotplug_register(candidate,PAGE_SIZE);
	check(!overlap&&errno==EEXIST,"hotplug rejects overlapping metadata extents");
	check(!mm_page_hotplug_movable_online(),"a registered range is not looked for by movable allocations");
	if(mm_page_hotplug_online(range)!=0){
		check(false,"online hotplug metadata for the offline check");
		(void)mm_page_hotplug_unregister(range);
		return;
	}
	check(mm_page_hotplug_movable_online(),"a range online whole is looked for by movable allocations");
	start_pfn=candidate>>PAGE_SIZE_BITS;
	spinlock_lock(&page_lock);
	compact_active=true;
	compact_start_pfn=start_pfn;
	compact_end_pfn=start_pfn+1;
	spinlock_unlock(&page_lock);
#ifdef CONFIG_MM_SELFTEST
	mm_page_hotplug_test_set_errno_sentinel(EINTR);
#endif
	offline=mm_page_hotplug_offline(range);
#ifdef CONFIG_MM_SELFTEST
	mm_page_hotplug_test_set_errno_sentinel(0);
#endif
	spinlock_lock(&page_lock);
	compact_active=false;
	compact_start_pfn=compact_end_pfn=0;
	spinlock_unlock(&page_lock);
	check(offline==EBUSY,"offline rejects a concurrent compaction transaction");
	check(mm_page_hotplug_offline(range)==0,"online hotplug memory can be taken offline");
	check(!mm_page_hotplug_movable_online(),"an offline range is no longer looked for");
	check(mm_page_hotplug_unregister(range)==0,"hotplug unregisters an offline metadata extent");
	check(!mm_page_hotplug_registered(),"unregister disables hotplug retry scan");
	check(
		pfn_to_page(candidate>>PAGE_SIZE_BITS)==NULL,
		"unregistered hotplug metadata stays hidden"
	);
}

/* A partial online refuses parts outside the range, unaligned or unsorted. */
void test_hotplug_online_parts(void){
	mm_page_hotplug_part part;
	mm_page_hotplug_part twice[2];
	mm_page_hotplug*range;
	uintn_t candidate;
	bool have_phys;

	have_phys=hotplug_test_phys(&candidate);
	check(have_phys,"partial online fixture finds an unused physical page");
	if(!have_phys)return;
	range=mm_page_hotplug_register(candidate,PAGE_SIZE);
	check(range!=NULL,"partial online fixture registers one page");
	if(!range)return;
	check(mm_page_hotplug_online_parts(range,NULL,1)==EINVAL,"partial online needs parts");
	part.phys=candidate;
	part.len=PAGE_SIZE;
	check(mm_page_hotplug_online_parts(range,&part,0)==EINVAL,"partial online needs a part");
	part.len=PAGE_SIZE/2;
	check(mm_page_hotplug_online_parts(range,&part,1)==EINVAL,"partial online refuses an unaligned part");
	part.len=PAGE_SIZE*2;
	check(mm_page_hotplug_online_parts(range,&part,1)==EINVAL,"partial online refuses a part past the range");
	part.phys=candidate+PAGE_SIZE;
	part.len=PAGE_SIZE;
	check(mm_page_hotplug_online_parts(range,&part,1)==EINVAL,"partial online refuses a part after the range");
	twice[0].phys=candidate;
	twice[0].len=PAGE_SIZE;
	twice[1]=twice[0];
	check(mm_page_hotplug_online_parts(range,twice,2)==EINVAL,"partial online refuses overlapping parts");
	check(
		pfn_to_page(candidate>>PAGE_SIZE_BITS)==NULL,
		"a refused partial online leaves the range offline"
	);
	check(mm_page_hotplug_unregister(range)==0,"partial online fixture unregisters");
	/* a range onlined in parts, whole: it never counts as movable, even offline */
	range=mm_page_hotplug_register(candidate,PAGE_SIZE);
	check(range!=NULL,"parts offline fixture registers one page");
	if(!range)return;
	part.phys=candidate;
	part.len=PAGE_SIZE;
	check(mm_page_hotplug_online_parts(range,&part,1)==0&&!mm_page_hotplug_movable_online(),
		"a range onlined in parts is not looked for by movable allocations");
	check(mm_page_hotplug_offline(range)==0,"a range onlined in parts can go offline once free");
	check(!mm_page_hotplug_movable_online(),
		"taking a parts range offline leaves the movable count alone");
	check(mm_page_hotplug_unregister(range)==0,"parts offline fixture unregisters");
}
