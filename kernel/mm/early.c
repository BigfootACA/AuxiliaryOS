/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Early boot memory pool
 *
 * The page allocator needs mem_map, mem_map needs the physical memory map,
 * and building the physical memory map allocates list nodes. Something has to
 * come first, so this is it: a small first fit allocator over the 2 MiB
 * .setup.heap section that is part of the kernel image.
 *
 * It stays alive for the whole run rather than being handed over, because
 * allocations made during boot are freed long after the buddy allocator takes
 * over. mm_mem_free() routes a pointer back here by address range, so an
 * early allocation is always freed by the allocator that made it.
 *
 */

#define TAG "mm-early"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/mm/unusable.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/mm/page.h>

/*
 * Blocks are kept in address order in one doubly linked run so that adjacent
 * free blocks can be merged on free. The header sits immediately before the
 * payload; 32 bytes keeps every payload 16 byte aligned, which is the worst
 * alignment the C ABI can ask for without an explicit request.
 */
#define EARLY_MAGIC ULL(0x594C524145584D58)
#define EARLY_ALIGN 16
#define EARLY_BLOCK_SIZE 32

typedef struct early_block early_block;
struct early_block{
	uint64_t magic;
	early_block*prev;
	early_block*next;
	// payload size, not counting this header
	uint32_t size;
	bool used;
	uint8_t pad[
		EARLY_BLOCK_SIZE-sizeof(uint64_t)-
		sizeof(early_block*)*2-sizeof(uint32_t)-sizeof(bool)
	];
}cdecl_attr_packed;

static_assert(sizeof(early_block)==EARLY_BLOCK_SIZE,"early_block size mismatch");
static_assert(sizeof(early_block)%EARLY_ALIGN==0,"early_block alignment mismatch");

static early_block*early_head=NULL;
static void*early_start=NULL;
static void*early_end=NULL;
static size_t early_used_bytes=0;
static spinlock early_lock=spinlock_initiator;

static void*block_data(early_block*b){
	return (void*)b+sizeof(early_block);
}

static early_block*data_block(const void*p){
	return (early_block*)((void*)p-sizeof(early_block));
}

void mm_early_init(void){
	size_t size;
	if(unlikely(early_head))return;
	early_start=&setupheap_start;
	early_end=&setupheap_end;
	size=(uintn_t)early_end-(uintn_t)early_start;
	PANIC_IF(size<=sizeof(early_block)*4,"Early heap too small");
	early_head=early_start;
	memzero(early_head,sizeof(early_block));
	early_head->magic=EARLY_MAGIC;
	early_head->size=size-sizeof(early_block);
	early_head->used=false;
}

bool mm_early_is_ready(void){
	return early_head!=NULL;
}

/*
 * Drop every allocation and mark the pool uninitialized again. Only the UEFI
 * loader uses this, right before it jumps into the kernel proper: the kernel
 * re-runs mm_heap_init() and must not inherit the loader's allocations.
 */
void mm_early_reset(void){
	early_head=NULL;
	early_start=NULL;
	early_end=NULL;
	early_used_bytes=0;
}

bool mm_early_owns(const void*ptr){
	if(unlikely(!ptr||!early_head))return false;
	return (uintn_t)ptr>(uintn_t)early_start&&(uintn_t)ptr<(uintn_t)early_end;
}

size_t mm_early_used(void){
	return early_used_bytes;
}

size_t mm_early_total(void){
	if(unlikely(!early_head))return 0;
	return (uintn_t)early_end-(uintn_t)early_start;
}

size_t mm_early_size_of(const void*ptr){
	early_block*b;
	if(unlikely(!mm_early_owns(ptr)))return 0;
	b=data_block(ptr);
	if(unlikely(b->magic!=EARLY_MAGIC))return 0;
	return b->size;
}

// split b so that it holds exactly want bytes, if the remainder is worth it
static void split_block(early_block*b,size_t want){
	early_block*n;
	if(b->size<want+sizeof(early_block)+EARLY_ALIGN)return;
	n=block_data(b)+want;
	memzero(n,sizeof(early_block));
	n->magic=EARLY_MAGIC;
	n->size=b->size-want-sizeof(early_block);
	n->used=false;
	n->prev=b;
	n->next=b->next;
	if(b->next)b->next->prev=n;
	b->next=n;
	b->size=want;
}

void*mm_early_alloc(size_t size,size_t align){
	early_block*b;
	uintn_t data,aligned;
	size_t want,lead;
	if(unlikely(!early_head))return NULL;
	if(unlikely(size==0))return NULL;
	if(align<EARLY_ALIGN)align=EARLY_ALIGN;
	if(unlikely((align&(align-1))!=0))return NULL;
	// leave room to move the payload up to the requested alignment
	want=round_up(size,EARLY_ALIGN);
	if(unlikely(want<size))return NULL;
	spinlock_lock(&early_lock);
	for(b=early_head;b;b=b->next){
		if(b->used)continue;
		data=(uintn_t)block_data(b);
		aligned=round_up(data,align);
		lead=aligned-data;
		/*
		 * If the payload has to move to satisfy the alignment, the gap
		 * has to be big enough to hold a whole block header, otherwise
		 * the freed pointer could not be found again.
		 */
		if(lead>0&&lead<sizeof(early_block)){
			aligned=round_up(data+sizeof(early_block),align);
			lead=aligned-data;
		}
		if(b->size<lead+want)continue;
		if(lead>0){
			// carve the alignment padding off as its own free block
			split_block(b,lead-sizeof(early_block));
			b=b->next;
			if(unlikely(!b))continue;
			if(unlikely((uintn_t)block_data(b)!=aligned))continue;
		}
		split_block(b,want);
		b->used=true;
		early_used_bytes+=b->size;
		spinlock_unlock(&early_lock);
		return block_data(b);
	}
	spinlock_unlock(&early_lock);
	return NULL;
}

// fold b together with any free neighbours, early_lock must be held
static void merge_block(early_block*b){
	early_block*n;
	while((n=b->next)&&!n->used){
		if(block_data(b)+b->size!=(void*)n)break;
		b->size+=n->size+sizeof(early_block);
		b->next=n->next;
		if(n->next)n->next->prev=b;
		memzero(n,sizeof(early_block));
	}
}

void mm_early_free(void*ptr){
	early_block*b,*p;
	if(unlikely(!ptr))return;
	if(WARN_ON(!mm_early_owns(ptr)))return;
	b=data_block(ptr);
	if(WARN_ON(b->magic!=EARLY_MAGIC))return;
	if(WARN_ON(!b->used))return;
	spinlock_lock(&early_lock);
	b->used=false;
	if(early_used_bytes>=b->size)early_used_bytes-=b->size;
	merge_block(b);
	// also fold into the block in front of us when it is free
	if((p=b->prev)&&!p->used)merge_block(p);
	spinlock_unlock(&early_lock);
}

/* As mm_early_reserve_phys(), without the error a caller with a fallback does not want. */
uintn_t mm_early_try_reserve_phys(const char*name,size_t size,size_t align){
	size_t i;
	memory_map item;
	uintn_t base,end;
	if(unlikely(size==0))return 0;
	if(align<PAGE_SIZE)align=PAGE_SIZE;
	size=round_up(size,PAGE_SIZE);
	for(i=0;mm_get_phy_map_item(&item,MEM_AVAILABLE,i);i++){
		uintn_t at=item.base,bank_end=item.base+item.size;
		size_t run;
		if(!item.flags.bits.readable||!item.flags.bits.writable)continue;
		/* only what a kexec handover left usable (all of it otherwise) */
		while((run=mm_usable_next(&at,bank_end))){
			base=round_up(at,align);
			end=at+run;
			at=end;
			if(base>=end||end-base<size)continue;
			/*
			 * Marking it MEM_KERNEL splits the available entry around it in
			 * mm_phy_map_sort(), so the page allocator never sees it.
			 */
			if(mm_add_phy_mem_simple(name,MEM_KERNEL,base,size,MEM_FLAG_RW)!=0)continue;
			log_debug(
				"reserved %"FMT_S" bytes at 0x%"FMT_HN" for %s",
				size,base,name
			);
			return base;
		}
	}
	return 0;
}

/*
 * Carve a physical range out of a MEM_AVAILABLE entry and reserve it, so that
 * mm_mem_init() never turns it into heap. Used for mem_map, which is far too
 * big to come out of the early pool.
 */
/* The largest run mm_early_try_reserve_phys() could give with this alignment. */
size_t mm_early_largest_phys(size_t align){
	memory_map item;
	size_t best=0;
	if(align<PAGE_SIZE)align=PAGE_SIZE;
	for(size_t i=0;mm_get_phy_map_item(&item,MEM_AVAILABLE,i);i++){
		uintn_t at=item.base,end=round_down(item.base+item.size,PAGE_SIZE);
		size_t run;
		if(!item.flags.bits.readable||!item.flags.bits.writable)continue;
		/* only what a kexec handover left usable (all of it otherwise) */
		while((run=mm_usable_next(&at,end))){
			uintn_t base=round_up(at,align);
			if(base<at+run&&at+run-base>best)best=at+run-base;
			at+=run;
		}
	}
	return best;
}

uintn_t mm_early_reserve_phys(const char*name,size_t size,size_t align){
	uintn_t base=mm_early_try_reserve_phys(name,size,align);
	if(!base&&size)log_error("no available memory to reserve %"FMT_S" bytes for %s",(size_t)round_up(size,PAGE_SIZE),name);
	return base;
}

/*
 * After a kexec handover whose unusable pages leave no run big enough:
 * reserve one stretch of a RAM bank, unusable pages and all, whose usable
 * runs hold need bytes when each run is used in whole units (a run holds
 * run/unit of them). It is a single MEM_KERNEL entry however many runs it
 * spans; its unusable pages are never mapped (mm_mmu_init()) or allocated.
 * The caller places its data in the stretch's runs (mm_usable_next()).
 * Highest bank first, to leave low memory to devices that need it.
 */
/*
 * In [at, end): the first stretch whose usable runs hold need bytes in whole
 * units, inside one range of the bitmap: the gap between two ranges is the
 * old system's, and a stretch over it would be mapped as one entry.
 */
bool mm_stretch_plan(uintn_t at,uintn_t end,size_t need,size_t unit,uintn_t*first,uintn_t*last){
	uintn_t start=0;
	size_t run,got=0;
	/* unit stays exact: a run holds run/unit whole units, however unit falls on pages */
	if(!first||!last||!need||!unit)return false;
	while((run=mm_usable_next(&at,end))){
		if(got&&!mm_unusable_same_range(start,at))got=0;
		if(run>=unit){
			if(!got)start=at;
			got+=run/unit*unit;	/* unit need not be a power of two */
		}
		at+=run;
		if(got>=need){
			*first=start,*last=at;
			return true;
		}
	}
	return false;
}

uintn_t mm_early_reserve_stretch(const char*name,size_t need,size_t unit,size_t*span){
	memory_map item;
	size_t count=0;
	if(unlikely(!need||!span||!unit))return 0;
	while(mm_get_phy_map_item(&item,MEM_AVAILABLE,count))count++;
	for(size_t i=count;i-->0;){
		if(!mm_get_phy_map_item(&item,MEM_AVAILABLE,i))continue;
		if(!item.flags.bits.readable||!item.flags.bits.writable)continue;
		uintn_t first,last;
		if(!mm_stretch_plan(item.base,round_down(item.base+item.size,PAGE_SIZE),need,unit,&first,&last))continue;
		if(mm_add_phy_mem_simple(name,MEM_KERNEL,first,last-first,MEM_FLAG_RW)!=0)continue;
		log_info("reserved a %"FMT_S"-byte stretch at 0x%"FMT_HN" for %s",(size_t)(last-first),first,name);
		*span=last-first;
		return first;
	}
	log_error("no RAM bank holds %"FMT_S" bytes for %s in runs of %"FMT_S" bytes",need,name,unit);
	return 0;
}
