/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Dynamically registered page metadata and whole-range hotplug operations. */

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
#include<kernel/mm/hotplug.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include "page-allocator-private.h"
#include<kernel/mm/inventory.h>

#define MM_HOTPLUG_MAX_RANGES 1024U
#define MM_HOTPLUG_MAX_CHUNKS 4096U
#define MM_HOTPLUG_METADATA_MAX (UL(512)*1024U*1024U)

enum mm_page_section_state{
	MM_PAGE_SECTION_UNUSED,
	MM_PAGE_SECTION_REGISTERED,
	MM_PAGE_SECTION_ONLINING,
	MM_PAGE_SECTION_ONLINE,
	MM_PAGE_SECTION_DEAD,
};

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
}mm_page_section;

static mm_page_section hotplug_sections[MM_HOTPLUG_MAX_RANGES];
static page*boot_chunks[MM_HOTPLUG_MAX_RANGES];
static unsigned hotplug_section_count;
static uint32_t hotplug_next_section_id;
static size_t hotplug_metadata_bytes;
static spinlock hotplug_lock=spinlock_initiator;

/* Sections are never taken back out of the table, so none ever registered means no hotplug page exists. */
bool mm_page_hotplug_registered(void){
	return __atomic_load_n(&hotplug_section_count,__ATOMIC_ACQUIRE)!=0;
}

static page*hotplug_page(const mm_page_hotplug*range,size_t index){
	return range->chunks[index/MM_HOTPLUG_CHUNK_PAGES]+index%MM_HOTPLUG_CHUNK_PAGES;
}

static void*hotplug_zalloc(size_t size){
	void*buffer=mm_slab_alloc_flags(size,MM_ALLOC_RECLAIM);
	if(buffer)memzero(buffer,size);
	return buffer;
}

static page*hotplug_lookup_pfn(uintn_t pfn,bool include_transition){
	unsigned count=__atomic_load_n(&hotplug_section_count,__ATOMIC_ACQUIRE);
	for(unsigned i=0;i<count;i++){
		mm_page_section*section=&hotplug_sections[i];
		mm_page_hotplug*range=&section->range;
		uint8_t state=__atomic_load_n(&section->state,__ATOMIC_ACQUIRE);
		if(state!=MM_PAGE_SECTION_ONLINE&&(!include_transition||state!=MM_PAGE_SECTION_ONLINING))continue;
		if(pfn<section->start_pfn||pfn-section->start_pfn>=range->page_count)continue;
		return hotplug_page(range,pfn-section->start_pfn);
	}
	return NULL;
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
	size_t hole=limit;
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
	if(unlikely(!(chunks=hotplug_zalloc(bytes))))return NULL;
	for(size_t chunk=0;chunk<chunk_count;chunk++){
		size_t chunk_pages=MIN((size_t)MM_HOTPLUG_CHUNK_PAGES,count-chunk*MM_HOTPLUG_CHUNK_PAGES);
		chunks[chunk]=hotplug_zalloc(chunk_pages*sizeof(page));
		if(unlikely(!chunks[chunk])){
			for(size_t old=0;old<chunk;old++)free(chunks[old]);
			free(chunks);
			return NULL;
		}
	}
	if(unlikely(!hotplug_reserve_section_ids(chunk_count,&first_section_id))){
		for(size_t i=0;i<chunk_count;i++)free(chunks[i]);
		free(chunks);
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
		for(size_t i=0;i<chunk_count;i++)free(chunks[i]);
		free(chunks);
		EPRET(ENOSPC);
	}
	if(hotplug_overlaps_locked(start,count)){
		spinlock_unlock(&hotplug_lock);
		for(size_t i=0;i<chunk_count;i++)free(chunks[i]);
		free(chunks);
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
	__atomic_store_n(&hotplug_section_count,slot+1U,__ATOMIC_RELEASE);
	spinlock_unlock(&hotplug_lock);
	return &section->range;
}

static int boot_register_range(uintn_t phys,size_t len){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	mm_page_section*section;
	size_t count=len/PAGE_SIZE,bytes;
	uintn_t start=phys>>PAGE_SIZE_BITS,phys_meta,virt;
	uint32_t section_id;
	unsigned slot=hotplug_section_count;
	page*pages;
	if(unlikely(!len||phys%PAGE_SIZE||len%PAGE_SIZE||slot>=MM_HOTPLUG_MAX_RANGES))return EINVAL;
	if(unlikely(count>SIZE_MAX/sizeof(page)))return EOVERFLOW;
	bytes=count*sizeof(page);
	if(unlikely(bytes>MM_HOTPLUG_METADATA_MAX-hotplug_metadata_bytes))return ENOSPC;
	phys_meta=mm_early_reserve_phys("page metadata",bytes,PAGE_SIZE);
	if(unlikely(!phys_meta))return ENOMEM;
	virt=mm_map_kernel_phy_block(phys_meta,round_up(bytes,PAGE_SIZE),MEM_KERNEL,flags);
	if(unlikely(!virt))return ENOMEM;
	pages=(page*)virt;
	memzero(pages,bytes);
	if(unlikely(!hotplug_reserve_section_ids(1,&section_id)))return ENOSPC;
	for(size_t i=0;i<count;i++){
		pages[i].pfn=start+i;
		pages[i].section_id=section_id;
		pages[i].nid=MM_PAGE_NID_NONE;
		pages[i].zone=MM_PAGE_ZONE_NONE;
	}
	section=&hotplug_sections[slot];
	section->range.chunks=&boot_chunks[slot];
	section->range.chunk_count=1;
	section->range.phys=phys;
	section->range.len=len;
	section->range.page_count=count;
	section->range.section=slot;
	section->start_pfn=start;
	boot_chunks[slot]=pages;
	hotplug_metadata_bytes+=bytes;
	__atomic_store_n(&section->state,MM_PAGE_SECTION_ONLINE,__ATOMIC_RELEASE);
	__atomic_store_n(&hotplug_section_count,slot+1U,__ATOMIC_RELEASE);
	return 0;
}

int mm_page_boot_init(void){
	struct{
		uintn_t phys;
		size_t len;
	}ranges[MM_HOTPLUG_MAX_RANGES];
	memory_map item;
	size_t count=0;
	int r;
	for(size_t i=0;mm_get_phy_map_item(&item,MEM_AVAILABLE,i);i++){
		uintn_t base,end;
		if(!item.flags.bits.readable||!item.flags.bits.writable)continue;
		base=round_up(item.base,PAGE_SIZE);
		end=round_down(item.base+item.size,PAGE_SIZE);
		if(base>=end)continue;
		if(count>=ARRAYLEN(ranges))return ENOSPC;
		ranges[count++]=(typeof(ranges[0])){.phys=base,.len=end-base};
	}
	if(!count)return ENODEV;
	mem_map_start_pfn=ranges[0].phys>>PAGE_SIZE_BITS;
	mem_map_end_pfn=(ranges[0].phys+ranges[0].len)>>PAGE_SIZE_BITS;
	for(size_t i=0;i<count;i++){
		uintn_t end=(ranges[i].phys+ranges[i].len)>>PAGE_SIZE_BITS;
		mem_map_start_pfn=MIN(mem_map_start_pfn,ranges[i].phys>>PAGE_SIZE_BITS);
		mem_map_end_pfn=MAX(mem_map_end_pfn,end);
	}
	for(size_t i=0;i<count;i++)
		if((r=boot_register_range(ranges[i].phys,ranges[i].len)))return r;
	mem_map=boot_chunks[0];
	return 0;
}

size_t mm_page_boot_metadata_bytes(void){
	return hotplug_metadata_bytes;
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
	mm_page_add_range(range->phys,range->len);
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
	if(unlikely(compact_active||(r=hotplug_validate_free_blocks_locked(range))!=0)){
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
	mm_inventory_write_end();
	spinlock_unlock(&hotplug_lock);
	return 0;
}
