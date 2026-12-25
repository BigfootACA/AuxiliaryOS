/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "mm-selftest-private.h"
#include "../../../mm/page_alloc/page-allocator-private.h"
#include <kernel/mm/page-range.h>

/* Three chunks of descriptors with no free block for one: single pages hold them, each at its place. */
static void hotplug_scattered(uintn_t top){
	const size_t pages=2U*MM_HOTPLUG_CHUNK_PAGES+3U,probes[]={0,1,255,256,511,512,pages-1U};
	uintn_t base=top-(pages-1U)*PAGE_SIZE;
	mm_page_hotplug*range;
	bool found=true;

	if(top<pages*PAGE_SIZE||mm_phy_range_conflicts(base,pages*PAGE_SIZE))return;
	mm_page_hotplug_test_scatter(true);
	range=mm_page_hotplug_register(base,pages*PAGE_SIZE);
	mm_page_hotplug_test_scatter(false);
	check(range!=NULL,"hotplug registers a range when RAM is too scattered for a block of its metadata");
	if(!range)return;
	for(size_t i=0;i<ARRAY_SIZE(probes);i++){
		page*p=NULL;
		found&=mm_page_hotplug_metadata_span(range,probes[i],1,&p)==1&&p&&p->pfn==(base>>PAGE_SIZE_BITS)+probes[i];
	}
	check(found,"every descriptor of it is found by its page");
	check(mm_page_hotplug_unregister(range)==0,"the scattered fixture unregisters");
}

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

/*
 * The fixture page has no memory and no linear mapping behind it, so it must
 * stay away from every owner while online. Withholding lasts until the range
 * is unregistered, which needs it offline again.
 */
static void hotplug_test_withhold(uintn_t phys){
	mm_page_test_withhold(phys>>PAGE_SIZE_BITS,(phys>>PAGE_SIZE_BITS)+1);
}

static bool hotplug_test_unregister(mm_page_hotplug*range){
	if(mm_page_hotplug_unregister(range)!=0)return false;
	mm_page_test_withhold(0,0);
	return true;
}

/* Whether an explicit claim of the online fixture page is refused. */
static bool hotplug_test_page_refused(uintn_t phys){
	mm_page_range_request request={
		.pages=1,.minimum=phys,.maximum=phys+PAGE_SIZE-1,
		.alignment_pages=1,.policy=MM_PAGE_RANGE_EXACT,
	};
	mm_page_range*range=mm_page_range_alloc(&request);
	if(range)mm_page_range_unref(range);
	return !range;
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
	hotplug_test_withhold(candidate);
	if(mm_page_hotplug_online(range)!=0){
		check(false,"online hotplug metadata for the offline check");
		(void)hotplug_test_unregister(range);
		return;
	}
	check(hotplug_test_page_refused(candidate),"the unbacked page online whole is not handed out");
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
	check(hotplug_test_unregister(range),"hotplug unregisters an offline metadata extent");
	check(!mm_page_hotplug_registered(),"unregister disables hotplug retry scan");
	check(
		pfn_to_page(candidate>>PAGE_SIZE_BITS)==NULL,
		"unregistered hotplug metadata stays hidden"
	);
	hotplug_scattered(candidate);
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
	hotplug_test_withhold(candidate);
	check(mm_page_hotplug_online_parts(range,&part,1)==0&&!mm_page_hotplug_movable_online(),
		"a range onlined in parts is not looked for by movable allocations");
	check(hotplug_test_page_refused(candidate),"the unbacked page online in parts is not handed out");
	check(mm_page_hotplug_offline(range)==0,"a range onlined in parts can go offline once free");
	check(!mm_page_hotplug_movable_online(),
		"taking a parts range offline leaves the movable count alone");
	check(hotplug_test_unregister(range),"parts offline fixture unregisters");
}

#define LOOKUP_SECTIONS 1200U
#define LOOKUP_PROBES 6000U

/* The sorted section lookup finds what the slot-by-slot scan finds. */
static unsigned lookup_mismatches(uintn_t first_pfn,uintn_t span,uint32_t*seed){
	unsigned bad=0;
	for(unsigned i=0;i<LOOKUP_PROBES;i++){
		int sorted,scanned;
		*seed=*seed*1103515245U+12345U;
		uintn_t pfn=first_pfn-8U+(uintn_t)(*seed>>4)%(span+16U);
		mm_page_hotplug_test_lookup(pfn,&sorted,&scanned);
		if(sorted!=scanned)bad++;
	}
	return bad;
}

void test_hotplug_sorted_lookup(void){
	static mm_page_hotplug*ranges[LOOKUP_SECTIONS];
	static uint16_t order[LOOKUP_SECTIONS];
	uintn_t top,base,first_pfn,span;
	uint32_t seed=0x5eed1234U;
	unsigned registered=0;
	bool ok=true;

	if(!hotplug_test_phys(&top)){
		check(false,"sorted lookup fixture finds an unused physical page");
		return;
	}
	/* one page each, a page apart, below the unused page found */
	span=(uintn_t)LOOKUP_SECTIONS*2U;
	if(top>>PAGE_SIZE_BITS<span+16U){
		check(false,"sorted lookup fixture has room below the unused page");
		return;
	}
	base=top-span*PAGE_SIZE;
	if(mm_phy_range_conflicts(base,span*PAGE_SIZE)){
		check(false,"sorted lookup fixture range is unused");
		return;
	}
	first_pfn=base>>PAGE_SIZE_BITS;
	for(unsigned i=0;i<LOOKUP_SECTIONS;i++)order[i]=(uint16_t)i;
	for(unsigned i=LOOKUP_SECTIONS-1;i>0;i--){
		seed=seed*1103515245U+12345U;
		unsigned j=(seed>>8)%(i+1U);
		uint16_t t=order[i];order[i]=order[j];order[j]=t;
	}
	/* registered out of address order, as pools and hotplug lists come */
	for(unsigned i=0;i<LOOKUP_SECTIONS;i++){
		unsigned n=order[i];
		ranges[n]=mm_page_hotplug_register(base+(uintn_t)n*2U*PAGE_SIZE,PAGE_SIZE);
		if(!ranges[n]){ok=false;break;}
		registered++;
	}
	check(ok,"register 1200 one-page sections out of order");
	check(lookup_mismatches(first_pfn,span,&seed)==0,
		"sorted lookup agrees with the scan on 6000 pfns among 1200 sections");
	for(unsigned i=0;i<LOOKUP_SECTIONS;i+=2)
		if(ranges[i]&&mm_page_hotplug_unregister(ranges[i])!=0)ok=false;
	check(ok,"unregister every other section");
	check(lookup_mismatches(first_pfn,span,&seed)==0,
		"sorted lookup agrees with the scan once half the sections died");
	for(unsigned i=1;i<LOOKUP_SECTIONS;i+=2)
		if(ranges[i]&&mm_page_hotplug_unregister(ranges[i])!=0)ok=false;
	check(ok&&registered==LOOKUP_SECTIONS,"unregister the rest");
	check(lookup_mismatches(first_pfn,span,&seed)==0,
		"sorted lookup finds nothing where every section died");
}
