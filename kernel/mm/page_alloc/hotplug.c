/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Boot and dynamically registered page metadata extents. */

#define TAG "mm-hotplug"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<platform.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/unusable.h>
#include<kernel/mm/hotplug.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include "page-allocator-private.h"
#include<kernel/mm/inventory.h>
#include<kernel/core/log.h>

/* a kexec's boot banks plus the ranges its hotplug list needs: a
 * page-precise /memory hand-over from Android is about 1500 of them */
#define MM_HOTPLUG_MAX_RANGES MM_PAGE_BOOT_MAX_RANGES
#define MM_HOTPLUG_MAX_CHUNKS 4096U
/*
 * Descriptors for about 7.5 GiB of hotplugged span: a kexec's hotplug list
 * and the reusable pools given back need some 90 MiB on a 16 GiB tablet.
 */
#define MM_HOTPLUG_METADATA_MAX (UL(256)*1024U*1024U)

enum mm_page_section_state{
	MM_PAGE_SECTION_UNUSED,
	MM_PAGE_SECTION_REGISTERED,
	MM_PAGE_SECTION_ONLINING,
	MM_PAGE_SECTION_ONLINE,
	MM_PAGE_SECTION_DEAD,
};
/* which section states a lookup accepts */
#define SECTION_STATES(include_transition) \
	(BIT(MM_PAGE_SECTION_ONLINE)|((include_transition)?BIT(MM_PAGE_SECTION_ONLINING):0U))

struct mm_page_hotplug{
	page**chunks;
	size_t chunk_count;
	uintn_t phys;
	size_t len;
	size_t page_count;
	unsigned section;
};

typedef struct mm_page_section{
	mm_page_hotplug range;
	uintn_t start_pfn;
	uint8_t state;
	/* online whole, so counted in hotplug_movable_count; under hotplug_lock */
	bool whole;
}mm_page_section;

static mm_page_section hotplug_sections[MM_HOTPLUG_MAX_RANGES];
static page*boot_chunks[MM_HOTPLUG_MAX_RANGES];
static unsigned hotplug_section_count;
static unsigned int hotplug_registered_count;
/* ranges online whole: their pages keep PAGE_PROP_HOTPLUG and may go offline */
static unsigned int hotplug_movable_count;
static uint32_t hotplug_next_section_id;
static size_t hotplug_metadata_bytes;
static size_t boot_metadata_bytes;
static bool boot_dense_metadata;
static mm_page_boot_range boot_ranges[MM_HOTPLUG_MAX_RANGES];
static spinlock hotplug_lock=spinlock_initiator;
/*
 * Slots of the live sections (not unused or dead) sorted by start_pfn. Live
 * sections never overlap, so the one holding a pfn is the last that starts
 * at or below it. Writers hold hotplug_lock and make hotplug_order_seq odd
 * while they move entries; a reader that sees it odd or changed scans the
 * slots instead of waiting, as it may interrupt the writer.
 */
static uint16_t hotplug_order[MM_HOTPLUG_MAX_RANGES];
static unsigned hotplug_order_count;
static unsigned hotplug_order_seq;
#ifdef CONFIG_MM_SELFTEST
static int hotplug_test_errno_sentinel;

void mm_page_hotplug_test_set_errno_sentinel(int error)
{
	hotplug_test_errno_sentinel = error;
}

/* As if no block were free: only single pages are left. */
static bool hotplug_test_scattered;

void mm_page_hotplug_test_scatter(bool scattered){
	hotplug_test_scattered=scattered;
}
#endif

bool mm_page_hotplug_registered(void){
	return __atomic_load_n(&hotplug_registered_count,__ATOMIC_ACQUIRE)!=0;
}

bool mm_page_hotplug_movable_online(void){
	return __atomic_load_n(&hotplug_movable_count,__ATOMIC_ACQUIRE)!=0;
}

static page*hotplug_page(const mm_page_hotplug*range,size_t index){
	if(range->chunk_count==1)return *range->chunks+index;
	return range->chunks[index/MM_HOTPLUG_CHUNK_PAGES]+index%MM_HOTPLUG_CHUNK_PAGES;
}

static void*hotplug_zalloc(size_t size){
#ifdef CONFIG_MM_SELFTEST
	if(hotplug_test_scattered&&size>PAGE_SIZE)return NULL;
#endif
	void*buffer=mm_slab_alloc_flags(size,MM_ALLOC_RECLAIM);
	if(buffer)memzero(buffer,size);
	return buffer;
}

static void hotplug_free_chunks(page**chunks,size_t chunk_count,void*scattered){
	if(scattered){
		vfree(scattered);
		return;
	}
	for(size_t i=0;i<chunk_count;i++)free(chunks[i]);
	free(chunks);
}

/*
 * The table of a range's descriptor chunks and the chunks, zeroed. RAM may
 * be too scattered for a block that holds a chunk: then one mapping of
 * single pages, given in scattered, holds the table and all of them.
 */
static page**hotplug_alloc_chunks(size_t count,size_t chunk_count,void**scattered){
	const size_t chunk_bytes=MM_HOTPLUG_CHUNK_PAGES*sizeof(page),table=round_up(chunk_count*sizeof(page*),(size_t)64);
	page**chunks=hotplug_zalloc(chunk_count*sizeof(*chunks));
	size_t chunk=0;
	*scattered=NULL;
	if(chunks){
		for(;chunk<chunk_count;chunk++)
			if(!(chunks[chunk]=hotplug_zalloc(MIN(chunk_bytes,count*sizeof(page)-chunk*chunk_bytes))))break;
		if(chunk==chunk_count)return chunks;
		hotplug_free_chunks(chunks,chunk,NULL);
	}
	if(!(chunks=vzalloc(table+count*sizeof(page))))return NULL;
	for(chunk=0;chunk<chunk_count;chunk++)chunks[chunk]=(page*)((uint8_t*)chunks+table+chunk*chunk_bytes);
	*scattered=chunks;
	return chunks;
}

static void hotplug_order_write_begin(void){
	__atomic_store_n(&hotplug_order_seq,hotplug_order_seq+1U,__ATOMIC_RELAXED);
	__atomic_thread_fence(__ATOMIC_RELEASE);
}

static void hotplug_order_write_end(void){
	__atomic_store_n(&hotplug_order_seq,hotplug_order_seq+1U,__ATOMIC_RELEASE);
}

/* Under hotplug_lock: list a slot that became live. */
static void hotplug_order_insert_locked(unsigned slot){
	uintn_t start=hotplug_sections[slot].start_pfn;
	unsigned pos=hotplug_order_count;
	while(pos>0&&hotplug_sections[hotplug_order[pos-1]].start_pfn>start){
		__atomic_store_n(&hotplug_order[pos],hotplug_order[pos-1],__ATOMIC_RELAXED);
		pos--;
	}
	__atomic_store_n(&hotplug_order[pos],(uint16_t)slot,__ATOMIC_RELAXED);
	__atomic_store_n(&hotplug_order_count,hotplug_order_count+1U,__ATOMIC_RELAXED);
}

/* Under hotplug_lock: drop a slot that died. */
static void hotplug_order_remove_locked(unsigned slot){
	unsigned pos=0;
	while(pos<hotplug_order_count&&hotplug_order[pos]!=slot)pos++;
	if(pos==hotplug_order_count)return;
	for(;pos+1<hotplug_order_count;pos++)
		__atomic_store_n(&hotplug_order[pos],hotplug_order[pos+1],__ATOMIC_RELAXED);
	__atomic_store_n(&hotplug_order_count,hotplug_order_count-1U,__ATOMIC_RELAXED);
}

/*
 * The section holding pfn, if any, and the start of the next usable one
 * above it (*next, left alone when there is none). Gives false when a
 * writer got in the way and the caller must scan.
 */
static bool hotplug_order_find(uintn_t pfn,unsigned states,mm_page_section**found,uintn_t*next){
	unsigned seq=__atomic_load_n(&hotplug_order_seq,__ATOMIC_ACQUIRE);
	unsigned count,lo=0,hi;
	mm_page_section*hit=NULL;
	uintn_t above=UINTN_MAX;
	if(seq&1U)return false;
	count=__atomic_load_n(&hotplug_order_count,__ATOMIC_RELAXED);
	if(count>MM_HOTPLUG_MAX_RANGES)return false;
	hi=count;
	while(lo<hi){
		unsigned mid=lo+(hi-lo)/2;
		unsigned slot=__atomic_load_n(&hotplug_order[mid],__ATOMIC_RELAXED);
		if(slot>=MM_HOTPLUG_MAX_RANGES)return false;
		if(hotplug_sections[slot].start_pfn<=pfn)lo=mid+1;
		else hi=mid;
	}
	if(lo>0){
		unsigned slot=__atomic_load_n(&hotplug_order[lo-1],__ATOMIC_RELAXED);
		mm_page_section*section;
		uint8_t state;
		if(slot>=MM_HOTPLUG_MAX_RANGES)return false;
		section=&hotplug_sections[slot];
		state=__atomic_load_n(&section->state,__ATOMIC_ACQUIRE);
		if((states&BIT(state))&&pfn-section->start_pfn<section->range.page_count)hit=section;
	}
	for(unsigned i=lo;!hit&&next&&i<count;i++){
		unsigned slot=__atomic_load_n(&hotplug_order[i],__ATOMIC_RELAXED);
		uint8_t state;
		if(slot>=MM_HOTPLUG_MAX_RANGES)return false;
		state=__atomic_load_n(&hotplug_sections[slot].state,__ATOMIC_ACQUIRE);
		if(!(states&BIT(state)))continue;
		above=hotplug_sections[slot].start_pfn;
		break;
	}
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	if(__atomic_load_n(&hotplug_order_seq,__ATOMIC_RELAXED)!=seq)return false;
	*found=hit;
	if(next&&above!=UINTN_MAX)*next=above;
	return true;
}

/* The section holding pfn in one of states, slot by slot. */
static mm_page_section*hotplug_scan_pfn(uintn_t pfn,unsigned states){
	unsigned count;
	count=__atomic_load_n(&hotplug_section_count,__ATOMIC_ACQUIRE);
	for(unsigned i=0;i<count;i++){
		mm_page_section*section=&hotplug_sections[i];
		uint8_t state=__atomic_load_n(&section->state,__ATOMIC_ACQUIRE);
		if(!(states&BIT(state)))continue;
		if(pfn<section->start_pfn||pfn-section->start_pfn>=section->range.page_count)continue;
		return section;
	}
	return NULL;
}

#ifdef CONFIG_MM_SELFTEST
/* Both lookups for registered and live sections: the slot each finds, or -1. */
void mm_page_hotplug_test_lookup(uintn_t pfn,int*sorted,int*scanned){
	unsigned states=BIT(MM_PAGE_SECTION_REGISTERED)|BIT(MM_PAGE_SECTION_ONLINING)|BIT(MM_PAGE_SECTION_ONLINE);
	mm_page_section*section=NULL;
	*sorted=-2;
	if(hotplug_order_find(pfn,states,&section,NULL))
		*sorted=section?(int)section->range.section:-1;
	section=hotplug_scan_pfn(pfn,states);
	*scanned=section?(int)section->range.section:-1;
}
#endif

static page*hotplug_lookup_pfn(uintn_t pfn,bool include_transition){
	mm_page_section*section;
	if(boot_dense_metadata&&mem_map&&pfn>=mem_map_start_pfn&&pfn<mem_map_end_pfn)
		return &mem_map[pfn-mem_map_start_pfn];
	if(!hotplug_order_find(pfn,SECTION_STATES(include_transition),&section,NULL))
		section=hotplug_scan_pfn(pfn,SECTION_STATES(include_transition));
	return section?hotplug_page(&section->range,pfn-section->start_pfn):NULL;
}

page*mm_pfn_to_page(uintn_t pfn){
	return hotplug_lookup_pfn(pfn,false);
}

page*mm_pfn_to_page_any(uintn_t pfn){
	return hotplug_lookup_pfn(pfn,true);
}

size_t mm_page_hotplug_metadata_span(const mm_page_hotplug*range,size_t index,size_t limit,page**first){
	if(!first)return 0;
	*first=NULL;
	if(!range||!limit||index>=range->page_count)return 0;
	size_t remaining=range->chunk_count==1?
		range->page_count-index:
		MM_HOTPLUG_CHUNK_PAGES-index%MM_HOTPLUG_CHUNK_PAGES;
	*first=hotplug_page(range,index);
	return MIN(limit,MIN(remaining,range->page_count-index));
}

size_t mm_pfn_to_page_span_any(uintn_t pfn,size_t limit,page**first){
	if(!first)return 0;
	*first=NULL;
	if(!limit)return 0;
	if(limit-1>UINTN_MAX-pfn)limit=UINTN_MAX-pfn+1;
	if(boot_dense_metadata&&mem_map&&pfn>=mem_map_start_pfn&&pfn<mem_map_end_pfn){
		*first=mem_map+(pfn-mem_map_start_pfn);
		return MIN(limit,mem_map_end_pfn-pfn);
	}
	size_t hole=limit;
	if(boot_dense_metadata&&mem_map&&pfn<mem_map_start_pfn)
		hole=MIN(hole,mem_map_start_pfn-pfn);
	mm_page_section*found;
	uintn_t next=UINTN_MAX;
	if(hotplug_order_find(pfn,SECTION_STATES(true),&found,&next)){
		if(found)return mm_page_hotplug_metadata_span(&found->range,pfn-found->start_pfn,limit,first);
		return next==UINTN_MAX?hole:MIN(hole,next-pfn);
	}
	unsigned count=__atomic_load_n(&hotplug_section_count,__ATOMIC_ACQUIRE);
	for(unsigned i=0;i<count;i++){
		mm_page_section*section=&hotplug_sections[i];
		uint8_t state=__atomic_load_n(&section->state,__ATOMIC_ACQUIRE);
		if(state!=MM_PAGE_SECTION_ONLINE&&state!=MM_PAGE_SECTION_ONLINING)continue;
		if(pfn<section->start_pfn){
			hole=MIN(hole,section->start_pfn-pfn);
			continue;
		}
		size_t index=pfn-section->start_pfn;
		if(index<section->range.page_count)return mm_page_hotplug_metadata_span(&section->range,index,limit,first);
	}
	return hole;
}

static bool hotplug_reserve_section_ids(size_t count,uint32_t*first){
	uint32_t current,next;
	if(unlikely(!count||count>UINT32_MAX))return false;
	current=__atomic_load_n(&hotplug_next_section_id,__ATOMIC_RELAXED);
	for(;;){
		if(unlikely(current>UINT32_MAX-(uint32_t)count))return false;
		next=current+(uint32_t)count;
		if(__atomic_compare_exchange_n(
			&hotplug_next_section_id,&current,next,false,
			__ATOMIC_RELAXED,__ATOMIC_RELAXED
		)){
			*first=current+1U;
			return true;
		}
	}
}

static bool hotplug_overlaps_locked(uintn_t start,size_t count){
	uintn_t end=start+count;
	unsigned sections=hotplug_section_count;
	if(boot_dense_metadata&&mem_map&&start<mem_map_end_pfn&&end>mem_map_start_pfn)return true;
	for(unsigned i=0;i<sections;i++){
		mm_page_section*section=&hotplug_sections[i];
		uintn_t section_end;
		if(section->state==MM_PAGE_SECTION_UNUSED||section->state==MM_PAGE_SECTION_DEAD)continue;
		section_end=section->start_pfn+section->range.page_count;
		if(start<section_end&&end>section->start_pfn)return true;
	}
	return false;
}

static mm_page_section*hotplug_section_locked(mm_page_hotplug*range){
	mm_page_section*section;
	if(unlikely(!range||range->section>=hotplug_section_count))return NULL;
	section=&hotplug_sections[range->section];
	return &section->range==range?section:NULL;
}

mm_page_hotplug*mm_page_hotplug_register(uintn_t phys,size_t len){
	mm_page_section*section;
	page**chunks;
	void*scattered;
	uintn_t start;
	size_t count,chunk_count,bytes,metadata_bytes;
	uint32_t first_section_id;
	unsigned slot;
	if(unlikely(!len||phys%PAGE_SIZE||len%PAGE_SIZE||len>VIRT_MEMORY_SIZE||phys>VIRT_MEMORY_SIZE-len))EPRET(EINVAL);
	if(unlikely(mm_phy_range_conflicts(phys,len)))EPRET(EEXIST);
	count=len/PAGE_SIZE,start=phys>>PAGE_SIZE_BITS;
	if(unlikely(count>SIZE_MAX-MM_HOTPLUG_CHUNK_PAGES+1U||count>SIZE_MAX/sizeof(page)))EPRET(EOVERFLOW);
	chunk_count=(count+MM_HOTPLUG_CHUNK_PAGES-1)/MM_HOTPLUG_CHUNK_PAGES;
	if(unlikely(chunk_count>MM_HOTPLUG_MAX_CHUNKS||chunk_count>SIZE_MAX/sizeof(page*)))EPRET(EOVERFLOW);
	bytes=chunk_count*sizeof(page*);
	if(unlikely(count>SIZE_MAX/sizeof(page)||bytes>SIZE_MAX-count*sizeof(page)))EPRET(EOVERFLOW);
	metadata_bytes=bytes+count*sizeof(page);
	if(unlikely(metadata_bytes>MM_HOTPLUG_METADATA_MAX))EPRET(ENOSPC);
	if(unlikely(!(chunks=hotplug_alloc_chunks(count,chunk_count,&scattered))))return NULL;
	if(unlikely(!hotplug_reserve_section_ids(chunk_count,&first_section_id))){
		hotplug_free_chunks(chunks,chunk_count,scattered);
		EPRET(ENOSPC);
	}
	for(size_t chunk=0;chunk<chunk_count;chunk++){
		size_t chunk_pages=MIN((size_t)MM_HOTPLUG_CHUNK_PAGES,count-chunk*MM_HOTPLUG_CHUNK_PAGES);
		for(size_t i=0;i<chunk_pages;i++){
			page*p=&chunks[chunk][i];
			p->pfn=start+chunk*MM_HOTPLUG_CHUNK_PAGES+i;
			p->section_id=first_section_id+(uint32_t)chunk;
			p->properties=PAGE_PROP_HOTPLUG;
		}
	}
	spinlock_lock(&hotplug_lock);
	slot=hotplug_section_count;
	if(slot>=MM_HOTPLUG_MAX_RANGES||hotplug_metadata_bytes>MM_HOTPLUG_METADATA_MAX-metadata_bytes){
		spinlock_unlock(&hotplug_lock);
		hotplug_free_chunks(chunks,chunk_count,scattered);
		EPRET(ENOSPC);
	}
	if(hotplug_overlaps_locked(start,count)){
		spinlock_unlock(&hotplug_lock);
		hotplug_free_chunks(chunks,chunk_count,scattered);
		EPRET(EEXIST);
	}
	section=&hotplug_sections[slot];
	section->range.chunks=chunks;
	section->range.chunk_count=chunk_count;
	section->range.phys=phys;
	section->range.len=len;
	section->range.page_count=count;
	section->range.section=slot;
	section->start_pfn=start;
	hotplug_metadata_bytes+=metadata_bytes;
	__atomic_store_n(&section->state,MM_PAGE_SECTION_REGISTERED,__ATOMIC_RELEASE);
	hotplug_order_write_begin();
	hotplug_order_insert_locked(slot);
	hotplug_order_write_end();
	__atomic_add_fetch(&hotplug_registered_count,1U,__ATOMIC_RELEASE);
	__atomic_store_n(&hotplug_section_count,slot+1U,__ATOMIC_RELEASE);
	spinlock_unlock(&hotplug_lock);
	return &section->range;
}

static int boot_range_bounds(uintn_t base,uintn_t size,uintn_t*start,uintn_t*end){
	if(!start||!end)return EINVAL;
	*start=*end=0;
	if(!size)return 0;
	if(size>UINTN_MAX-base||base>UINTN_MAX-(PAGE_SIZE-1U))return EOVERFLOW;
	*end=round_down(base+size,PAGE_SIZE);
	*start=round_up(base,PAGE_SIZE);
	return 0;
}

int mm_page_boot_metadata_plan(
	const mm_page_boot_range*ranges,size_t count,mm_page_boot_plan*plan
){
	uintn_t base,end,pages,span;
	size_t page_count;
	int r;
	if(!plan||(!ranges&&count))return EINVAL;
	memzero(plan,sizeof(*plan));
	plan->start_pfn=UINTN_MAX;
	for(size_t i=0;i<count;i++){
		if((r=boot_range_bounds(ranges[i].base,ranges[i].size,&base,&end)))return r;
		if(base>=end)continue;
		pages=(end-base)>>PAGE_SIZE_BITS;
		page_count=(size_t)pages;
		if((uintn_t)page_count!=pages||page_count>SIZE_MAX-plan->total_pages)return EOVERFLOW;
		if(plan->range_count==SIZE_MAX)return EOVERFLOW;
		plan->range_count++;
		plan->total_pages+=page_count;
		plan->start_pfn=MIN(plan->start_pfn,base>>PAGE_SIZE_BITS);
		plan->end_pfn=MAX(plan->end_pfn,end>>PAGE_SIZE_BITS);
		plan->largest_range_bytes=MAX(plan->largest_range_bytes,end-base);
	}
	if(!plan->range_count)return ENODEV;
	if(plan->total_pages>SIZE_MAX/sizeof(page))return EOVERFLOW;
	plan->metadata_bytes=plan->total_pages*sizeof(page);
	if(plan->metadata_bytes>SIZE_MAX-(PAGE_SIZE-1U))return EOVERFLOW;
	plan->mapped_bytes=round_up(plan->metadata_bytes,PAGE_SIZE);
	span=plan->end_pfn-plan->start_pfn;
	if(span>SIZE_MAX/PAGE_SIZE||span>SIZE_MAX/sizeof(page))return EOVERFLOW;
	plan->dense_bytes=(size_t)span*sizeof(page);
	if(plan->dense_bytes>SIZE_MAX-(PAGE_SIZE-1U))return EOVERFLOW;
	plan->dense_mapped_bytes=round_up(plan->dense_bytes,PAGE_SIZE);
	return 0;
}

static int boot_metadata_dense(const mm_page_boot_plan*plan){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	uintn_t phys,virt;
	uintn_t start_pfn=plan->start_pfn,end_pfn=plan->end_pfn;
	size_t count,bytes=plan->dense_bytes,mapped=plan->dense_mapped_bytes;
	uint32_t section_id;
	page*pages;
	mm_page_section*section=&hotplug_sections[0];
	if(unlikely(start_pfn>=end_pfn))return ENODEV;
	count=(size_t)(end_pfn-start_pfn);
	if(unlikely((uintn_t)count!=end_pfn-start_pfn))return EOVERFLOW;
	if(unlikely(!hotplug_reserve_section_ids(1,&section_id)))return ENOSPC;
	phys=mm_early_reserve_phys("page metadata",mapped,PAGE_SIZE);
	if(unlikely(!phys))return ENOMEM;
	virt=mm_map_kernel_phy_block(phys,mapped,MEM_KERNEL,flags);
	if(unlikely(!virt))return ENOMEM;
	pages=(page*)virt;
	memzero(pages,bytes);
	for(size_t i=0;i<count;i++){
		pages[i].pfn=start_pfn+i;
		pages[i].section_id=section_id;
		pages[i].nid=MM_PAGE_NID_NONE;
		pages[i].zone=MM_PAGE_ZONE_NONE;
	}
	boot_chunks[0]=pages;
	section->range.chunks=&boot_chunks[0];
	section->range.chunk_count=1;
	section->range.phys=start_pfn<<PAGE_SIZE_BITS;
	section->range.len=count*PAGE_SIZE;
	section->range.page_count=count;
	section->range.section=0;
	section->start_pfn=start_pfn;
	boot_metadata_bytes=bytes;
	boot_dense_metadata=true;
	mem_map=pages;
	mem_map_start_pfn=start_pfn;
	mem_map_end_pfn=end_pfn;
	__atomic_store_n(&section->state,MM_PAGE_SECTION_ONLINE,__ATOMIC_RELEASE);
	hotplug_order_write_begin();
	hotplug_order_insert_locked(0);
	hotplug_order_write_end();
	__atomic_store_n(&hotplug_section_count,1U,__ATOMIC_RELEASE);
	return 0;
}

/*
 * No run holds every descriptor: a kexec from a fragmented system hands
 * over RAM in many small runs. Put them in pieces carved from the largest
 * runs left, chunk by chunk, so each piece takes a whole run and adds no
 * physical map entry. Descriptors of one section in one piece are
 * contiguous and share a section id, so buddy blocks still merge there.
 */
/*
 * No run holds the whole page array (a kexec handover's unusable pages cut
 * every one): one chunk of MM_HOTPLUG_CHUNK_PAGES descriptors per run slot,
 * packed into the usable runs of one reserved stretch (a single physical map
 * entry however many runs), each run mapped on its own.
 */
static int boot_metadata_chunked(const mm_page_boot_plan*plan,size_t count){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	size_t total_chunks=0,reserved=0,pieces=0,run=0,span=0,chunk_max=MM_HOTPLUG_CHUNK_PAGES*sizeof(page);
	uintn_t cur=0,end=0,phys,virt,at,stretch_end;
	uint32_t first_id;
	page**ptrs;
	size_t k=0;
	for(size_t i=0;i<count;i++)
		total_chunks+=(hotplug_sections[i].range.page_count+MM_HOTPLUG_CHUNK_PAGES-1)/MM_HOTPLUG_CHUNK_PAGES;
	if(unlikely(!hotplug_reserve_section_ids(total_chunks,&first_id)))return ENOSPC;
	/* the chunk table, in RAM or else in the kernel's own early heap */
	phys=mm_early_try_reserve_phys("page metadata chunks",total_chunks*sizeof(page*),PAGE_SIZE);
	if(phys){
		virt=mm_map_kernel_phy_block(phys,round_up(total_chunks*sizeof(page*),PAGE_SIZE),MEM_KERNEL,flags);
		if(unlikely(!virt))return ENOMEM;
		reserved+=round_up(total_chunks*sizeof(page*),PAGE_SIZE);
		ptrs=(page**)virt;
	}else if(!(ptrs=mm_early_alloc(total_chunks*sizeof(page*),sizeof(page*))))return ENOMEM;
	phys=mm_early_reserve_stretch("page metadata",total_chunks*chunk_max,chunk_max,&span);
	if(unlikely(!phys))return ENOMEM;
	at=phys,stretch_end=phys+span;
	for(size_t i=0;i<count;i++){
		mm_page_section*section=&hotplug_sections[i];
		size_t page_count=section->range.page_count;
		size_t chunks=(page_count+MM_HOTPLUG_CHUNK_PAGES-1)/MM_HOTPLUG_CHUNK_PAGES;
		bool new_run=true;
		section->range.chunks=&ptrs[k];
		section->range.chunk_count=chunks;
		section->range.section=i;
		for(size_t c=0;c<chunks;c++,k++){
			size_t pages=MIN((size_t)MM_HOTPLUG_CHUNK_PAGES,page_count-c*MM_HOTPLUG_CHUNK_PAGES);
			size_t bytes=pages*sizeof(page);
			while(end-cur<bytes){
				size_t take=mm_usable_next(&at,stretch_end);
				if(unlikely(!take))return ENOMEM;
				if(take<bytes){
					at+=take;
					continue;
				}
				virt=mm_map_kernel_phy_block(at,take,MEM_KERNEL,flags);
				if(unlikely(!virt))return ENOMEM;
				memzero((void*)virt,take);
				cur=virt,end=virt+take;
				at+=take;
				reserved+=take;
				pieces++;
				new_run=true;
			}
			if(new_run)run++,new_run=false;
			page*extent=(page*)cur;
			ptrs[k]=extent;
			for(size_t n=0;n<pages;n++){
				extent[n].pfn=section->start_pfn+c*MM_HOTPLUG_CHUNK_PAGES+n;
				extent[n].section_id=first_id+(uint32_t)(run-1);
				extent[n].nid=MM_PAGE_NID_NONE;
				extent[n].zone=MM_PAGE_ZONE_NONE;
			}
			cur+=bytes;
		}
	}
	log_info(
		"page metadata: %"FMT_S" bytes in %"FMT_S" pieces, no run held them all",
		plan->metadata_bytes,pieces
	);
	boot_metadata_bytes=reserved;
	boot_dense_metadata=false;
	mem_map=ptrs[0];
	mem_map_start_pfn=plan->start_pfn;
	mem_map_end_pfn=plan->end_pfn;
	hotplug_order_write_begin();
	for(size_t i=0;i<count;i++){
		__atomic_store_n(&hotplug_sections[i].state,MM_PAGE_SECTION_ONLINE,__ATOMIC_RELEASE);
		hotplug_order_insert_locked((unsigned)i);
	}
	hotplug_order_write_end();
	__atomic_store_n(&hotplug_section_count,(unsigned)count,__ATOMIC_RELEASE);
	return 0;
}

/*
 * Not even a chunk fits into a run: map the pages of a stretch side by side,
 * however short its runs, for one array that is used like any other. Returns
 * its address, 0 on failure.
 */
static uintn_t boot_metadata_pages(size_t mapped){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	size_t span=0,run,done=0,pieces=0;
	uintn_t at=mm_early_reserve_stretch("page metadata",mapped,PAGE_SIZE,&span),end=at+span,virt;
	if(unlikely(!at||!(virt=vmalloc_reserve_boot(mapped))))return 0;
	for(;done<mapped&&(run=mm_usable_next(&at,end));at+=run){
		run=MIN(run,mapped-done);
		if(unlikely(mm_map_virt_to_phy(virt+done,at,run,MEM_KERNEL,flags)))break;
		done+=run,pieces++;
	}
	if(unlikely(done<mapped)){
		vfree((void*)virt);
		return 0;
	}
	log_info("page metadata: %"FMT_S" bytes in %"FMT_S" pieces, mapped side by side",mapped,pieces);
	return virt;
}

static int boot_metadata_sparse(
	const mm_page_boot_plan*plan,size_t range_count
){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	uintn_t base,end,phys,virt;
	size_t count=0,bytes=plan->metadata_bytes,mapped=plan->mapped_bytes;
	uint32_t first_section_id;
	page*pages;
	for(size_t i=0;i<range_count;i++){
		int r=boot_range_bounds(boot_ranges[i].base,boot_ranges[i].size,&base,&end);
		if(unlikely(r))return r;
		if(base>=end)continue;
		if(count>=MM_HOTPLUG_MAX_RANGES)return ENOSPC;
		mm_page_section*section=&hotplug_sections[count];
		section->start_pfn=base>>PAGE_SIZE_BITS;
		section->range.phys=base;
		section->range.len=end-base;
		section->range.page_count=(end-base)>>PAGE_SIZE_BITS;
		count++;
	}
	if(!count)return ENODEV;
	if(count!=plan->range_count)return EINVAL;
	phys=mm_early_try_reserve_phys("page metadata",mapped,PAGE_SIZE);
	if(!phys&&mm_early_largest_phys(PAGE_SIZE)>=MM_HOTPLUG_CHUNK_PAGES*sizeof(page)){
		int r=boot_metadata_chunked(plan,count);
		if(r!=ENOMEM)return r;
	}
	if(unlikely(!hotplug_reserve_section_ids(count,&first_section_id)))return ENOSPC;
	virt=phys?mm_map_kernel_phy_block(phys,mapped,MEM_KERNEL,flags):boot_metadata_pages(mapped);
	if(unlikely(!virt))return ENOMEM;
	pages=(page*)virt;
	memzero(pages,bytes);
	size_t offset=0;
	for(size_t i=0;i<count;i++){
		mm_page_section*section=&hotplug_sections[i];
		size_t page_count=section->range.page_count;
		page*extent=pages+offset;
		boot_chunks[i]=extent;
		section->range.chunks=&boot_chunks[i];
		section->range.chunk_count=1;
		section->range.section=i;
		for(size_t n=0;n<page_count;n++){
			extent[n].pfn=section->start_pfn+n;
			extent[n].section_id=first_section_id+(uint32_t)i;
			extent[n].nid=MM_PAGE_NID_NONE;
			extent[n].zone=MM_PAGE_ZONE_NONE;
		}
		offset+=page_count;
	}
	boot_metadata_bytes=bytes;
	boot_dense_metadata=false;
	mem_map=pages;
	mem_map_start_pfn=plan->start_pfn;
	mem_map_end_pfn=plan->end_pfn;
	hotplug_order_write_begin();
	for(size_t i=0;i<count;i++){
		__atomic_store_n(&hotplug_sections[i].state,MM_PAGE_SECTION_ONLINE,__ATOMIC_RELEASE);
		hotplug_order_insert_locked((unsigned)i);
	}
	hotplug_order_write_end();
	__atomic_store_n(&hotplug_section_count,(unsigned)count,__ATOMIC_RELEASE);
	return 0;
}

int mm_page_boot_init(void){
	memory_map item;
	mm_page_boot_plan plan;
	size_t count=0;
	int r;
	if((r=mm_mmu_prepare_boot(mm_get_phy_type_size(MEM_AVAILABLE))))return r;
	for(size_t i=0;mm_get_phy_map_item(&item,MEM_AVAILABLE,i);i++){
		if(!item.flags.bits.readable||!item.flags.bits.writable)continue;
		if(count>=ARRAYLEN(boot_ranges))return ENOSPC;
		boot_ranges[count++]=(mm_page_boot_range){.base=item.base,.size=item.size};
	}
	if((r=mm_page_boot_metadata_plan(boot_ranges,count,&plan)))return r;
	r=boot_metadata_sparse(&plan,count);
	if(!r)return 0;
	if(r==ENODEV)return r;
	return boot_metadata_dense(&plan);
}

size_t mm_page_boot_metadata_bytes(void){
	return boot_metadata_bytes;
}

int mm_page_hotplug_online(mm_page_hotplug*range){
	mm_page_section*section;
	spinlock_lock(&hotplug_lock);
	if(unlikely(!(section=hotplug_section_locked(range)))){
		spinlock_unlock(&hotplug_lock);
		RET(EINVAL);
	}
	if(unlikely(section->state==MM_PAGE_SECTION_ONLINE)){
		spinlock_unlock(&hotplug_lock);
		RET(EALREADY);
	}
	if(unlikely(section->state!=MM_PAGE_SECTION_REGISTERED)){
		spinlock_unlock(&hotplug_lock);
		RET(ENODEV);
	}
	__atomic_store_n(&section->state,MM_PAGE_SECTION_ONLINING,__ATOMIC_RELEASE);
	section->whole=true;
	__atomic_add_fetch(&hotplug_movable_count,1U,__ATOMIC_RELEASE);
	mm_page_add_range(range->phys,range->len);
	__atomic_store_n(&section->state,MM_PAGE_SECTION_ONLINE,__ATOMIC_RELEASE);
	spinlock_unlock(&hotplug_lock);
	return 0;
}

int mm_page_hotplug_online_parts(mm_page_hotplug*range,const mm_page_hotplug_part*parts,size_t count){
	mm_page_section*section;
	uintn_t end;
	if(unlikely(!range||!parts||!count))RET(EINVAL);
	end=range->phys;
	for(size_t i=0;i<count;i++){
		if(unlikely(!parts[i].len||parts[i].phys%PAGE_SIZE||parts[i].len%PAGE_SIZE))RET(EINVAL);
		if(unlikely(parts[i].phys<end||parts[i].phys>=range->phys+range->len))RET(EINVAL);
		if(unlikely(parts[i].len>range->phys+range->len-parts[i].phys))RET(EINVAL);
		end=parts[i].phys+parts[i].len;
	}
	spinlock_lock(&hotplug_lock);
	if(unlikely(!(section=hotplug_section_locked(range)))){
		spinlock_unlock(&hotplug_lock);
		RET(EINVAL);
	}
	if(unlikely(section->state!=MM_PAGE_SECTION_REGISTERED)){
		spinlock_unlock(&hotplug_lock);
		RET(section->state==MM_PAGE_SECTION_ONLINE?EALREADY:ENODEV);
	}
	__atomic_store_n(&section->state,MM_PAGE_SECTION_ONLINING,__ATOMIC_RELEASE);
	for(size_t i=0;i<count;i++){
		size_t first=(parts[i].phys-range->phys)>>PAGE_SIZE_BITS;
		size_t pages=parts[i].len>>PAGE_SIZE_BITS;
		/* never going offline, the parts serve kernel allocations too */
		for(size_t n=0;n<pages;n++)
			hotplug_page(range,first+n)->properties&=~PAGE_PROP_HOTPLUG;
		mm_page_add_range(parts[i].phys,parts[i].len);
	}
	__atomic_store_n(&section->state,MM_PAGE_SECTION_ONLINE,__ATOMIC_RELEASE);
	spinlock_unlock(&hotplug_lock);
	return 0;
}

static int hotplug_validate_free_blocks_locked(mm_page_hotplug*range){
	size_t covered=0;
	for(size_t at=0;at<range->page_count;){
		page*p=hotplug_page(range,at);
		size_t count;
		list*l;
		bool listed=false;
		if(unlikely(!has_bit(p->flags,PAGE_FLAG_FREE)||p->refcount!=0||p->order>=MAX_ORDER))return EUCLEAN;
		mm_zone*zone=mm_zone_for_page(p);
		if(unlikely(!zone))return EUCLEAN;
		count=UL(1)<<p->order;
		if(unlikely(count>range->page_count-at))return EUCLEAN;
		for(size_t i=1;i<count;i++){
			page*tail=hotplug_page(range,at+i);
			if(unlikely(!has_bit(tail->flags,PAGE_FLAG_FREE_TAIL)||tail->refcount!=0))return EUCLEAN;
		}
		for(l=zone->free_area[p->order].head;l;l=list_next(l))if(l==&p->node){
			listed=true;
			break;
		}
		if(unlikely(!listed))return EUCLEAN;
		covered+=count;
		at+=count;
	}
	return covered==range->page_count?0:EUCLEAN;
}

static void hotplug_remove_free_blocks_locked(mm_page_hotplug*range){
	for(size_t at=0;at<range->page_count;){
		page*p=hotplug_page(range,at);
		size_t count;
		mm_zone*zone;
		count=UL(1)<<p->order;
		zone=mm_zone_for_page(p);
		spinlock_lock(&zone->lock);
		list_queue_remove(&zone->free_area[p->order],&p->node);
		spinlock_unlock(&zone->lock);
		zone->free_pages-=count;
		zone->managed_pages-=count;
		at+=count;
	}
	for(size_t i=0;i<range->page_count;i++){
		page*p=hotplug_page(range,i);
		p->flags=0,p->refcount=0,p->order=0,p->cache=NULL,p->freelist=NULL;
		p->owner_mm=NULL,p->owner_va=0,p->inuse=0,p->objects=0;
		p->user_mappings=p->user_executable_mappings=0;
		p->kernel_executable_mappings=0;
		p->node.prev=p->node.next=NULL;
		memzero(p->slab_bitmap,sizeof(p->slab_bitmap));
	}
}

int mm_page_hotplug_offline(mm_page_hotplug*range){
	mm_page_section*section;
	uintn_t flags;
	int r;
	spinlock_lock(&hotplug_lock);
	if(unlikely(!(section=hotplug_section_locked(range)))){
		spinlock_unlock(&hotplug_lock);
		RET(EINVAL);
	}
	if(unlikely(section->state==MM_PAGE_SECTION_REGISTERED)){
		spinlock_unlock(&hotplug_lock);
		RET(EALREADY);
	}
	if(unlikely(section->state!=MM_PAGE_SECTION_ONLINE)){
		spinlock_unlock(&hotplug_lock);
		RET(ENODEV);
	}
	flags=spinlock_lock_irqsave(&page_lock);
	spinlock_lock(&refcount_lock);
#ifdef CONFIG_MM_SELFTEST
	r = hotplug_test_errno_sentinel;
#endif
	r=compact_active?EBUSY:hotplug_validate_free_blocks_locked(range);
	if(unlikely(r!=0)){
		spinlock_unlock(&refcount_lock);
		spinlock_unlock_irqrestore(&page_lock,flags);
		spinlock_unlock(&hotplug_lock);
		RET(r==EUCLEAN?EBUSY:r);
	}
	if(unlikely(free_pages_count<range->page_count||total_pages_count<range->page_count)){
		spinlock_unlock(&refcount_lock);
		spinlock_unlock_irqrestore(&page_lock,flags);
		spinlock_unlock(&hotplug_lock);
		RET(EUCLEAN);
	}
	mm_inventory_write_begin();
	hotplug_remove_free_blocks_locked(range);
	spinlock_unlock(&refcount_lock);
	free_pages_count-=range->page_count;
	total_pages_count-=range->page_count;
	update_watermarks_locked();
	__atomic_store_n(&section->state,MM_PAGE_SECTION_REGISTERED,__ATOMIC_RELEASE);
	/* a range onlined in parts never counted */
	if(section->whole)__atomic_sub_fetch(&hotplug_movable_count,1U,__ATOMIC_RELEASE);
	section->whole=false;
	mm_inventory_write_end();
	spinlock_unlock_irqrestore(&page_lock,flags);
	spinlock_unlock(&hotplug_lock);
	return 0;
}

int mm_page_hotplug_unregister(mm_page_hotplug*range){
	mm_page_section*section;
	spinlock_lock(&hotplug_lock);
	if(unlikely(!(section=hotplug_section_locked(range)))){
		spinlock_unlock(&hotplug_lock);
		RET(EINVAL);
	}
	if(unlikely(section->state==MM_PAGE_SECTION_ONLINE)){
		spinlock_unlock(&hotplug_lock);
		RET(EBUSY);
	}
	if(unlikely(section->state!=MM_PAGE_SECTION_REGISTERED)){
		spinlock_unlock(&hotplug_lock);
		RET(ENODEV);
	}
	/* pfn_to_page() returns raw pointers, so metadata cannot be freed without RCU. */
	mm_inventory_write_begin();
	__atomic_store_n(&section->state,MM_PAGE_SECTION_DEAD,__ATOMIC_RELEASE);
	hotplug_order_write_begin();
	hotplug_order_remove_locked(range->section);
	hotplug_order_write_end();
	__atomic_sub_fetch(&hotplug_registered_count,1U,__ATOMIC_RELEASE);
	mm_inventory_write_end();
	spinlock_unlock(&hotplug_lock);
	return 0;
}
