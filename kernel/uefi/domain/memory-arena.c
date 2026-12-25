/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"memory-arena.h"
#include"memory-views.h"
#include"private.h"
#include<kernel/firmware/efi-domain.h>
#include<kernel/mm/pinned-range.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/inventory.h>
#include<kernel/mm/page.h>

void efi_arena_primary(efi_domain*domain,efi_arena_view*view){
	*view=(efi_arena_view){
		.domain=domain,
		.memory=domain->memory,
		.pages=domain->pages,
		.free_pages=&domain->free_pages,
	};
}

void efi_arena_extra(efi_domain*domain,efi_memory_arena*arena,efi_arena_view*view){
	*view=(efi_arena_view){
		.domain=domain,
		.extra=arena,
		.memory=arena->memory,
		.pages=arena->pages,
		.free_pages=&arena->free_pages,
	};
}

efi_page_record*efi_arena_record(const efi_arena_view*view,size_t index){
	if(index>=view->pages)return NULL;
	if(!view->extra)return view->domain->records+index;
	return view->extra->chunks[index/EFI_ARENA_RECORDS_PER_CHUNK]+index%EFI_ARENA_RECORDS_PER_CHUNK;
}

bool efi_arena_find_locked(efi_domain*domain,uintn_t address,efi_arena_view*view){
	efi_arena_primary(domain,view);
	uintn_t base=mm_pinned_phys(view->memory);
	if(address>=base&&address-base<view->pages*PAGE_SIZE)return true;
	for(list*l=list_first(domain->arenas);l;l=list_next(l)){
		container_val(arena,l,efi_memory_arena,node);
		base=mm_pinned_phys(arena->memory);
		if(address>=base&&address-base<arena->pages*PAGE_SIZE){
			efi_arena_extra(domain,arena,view);
			return true;
		}
	}
	return false;
}

bool efi_arena_free_range(const efi_arena_view*view,size_t first,size_t pages){
	if(first>view->pages||pages>view->pages-first)return false;
	for(size_t i=0;i<pages;i++)if(efi_arena_record(view,first+i)->source!=EFI_ALLOCATION_FREE)return false;
	return true;
}

static void destroy_arena(efi_domain*domain,efi_memory_arena*arena){
	if(!arena)return;
	efi_private_uncharge(domain,arena->memory);
	if(arena->chunks)for(size_t i=0;i<arena->chunk_count;i++)if(arena->chunks[i])free_page(virt_to_page(arena->chunks[i]));
	mm_slab_free(arena->chunks);
	mm_pinned_unref(arena->memory);
	mm_slab_free(arena);
}

unsigned efi_arena_adopt_fail_at;

/* Takes over a claimed run as an arena, and releases it if that fails. `pages` is what the caller asked for; the rest stays conventional. */
static efi_status adopt_range(
	efi_domain*domain,mm_pinned_region*memory,size_t pages,uint32_t prot,uint32_t maximum,bool retained,efi_arena_view*view
){
	if(efi_private_charge(domain,memory)){
		mm_pinned_unref(memory);
		return EFI_OUT_OF_RESOURCES;
	}
	efi_memory_arena*arena=mm_slab_alloc_flags(sizeof(*arena),0);
	if(!arena){
		efi_private_uncharge(domain,memory);
		mm_pinned_unref(memory);
		return EFI_OUT_OF_RESOURCES;
	}
	*arena=(efi_memory_arena){.memory=memory,.retained=retained};
	arena->pages=arena->free_pages=mm_pinned_size(arena->memory)/PAGE_SIZE;
	arena->chunk_count=arena->pages/EFI_ARENA_RECORDS_PER_CHUNK+!!(arena->pages%EFI_ARENA_RECORDS_PER_CHUNK);
	if(arena->chunk_count>SIZE_MAX/sizeof(*arena->chunks))goto fail;
	arena->chunks=mm_slab_alloc_flags(arena->chunk_count*sizeof(*arena->chunks),0);
	if(!arena->chunks)goto fail;
	memzero(arena->chunks,arena->chunk_count*sizeof(*arena->chunks));
	for(size_t i=0;i<arena->chunk_count;i++){
		page*record_page=alloc_pages_flags(0,0);
		if(!record_page)goto fail;
		arena->chunks[i]=page_to_virt(record_page);
		memzero(arena->chunks[i],PAGE_SIZE);
	}
	/* Spare conventional pages keep their original access until allocated. */
	if(arena->pages!=pages)prot=maximum=EFI_PRIVATE_RAM_ACCESS;
	if(efi_domain_map_views(domain,memory,prot,maximum))goto fail;
	efi_inventory_lock();
	list*l=list_first(domain->arenas);
	uintn_t physical=mm_pinned_phys(arena->memory);
	while(l&&mm_pinned_phys(container_of(l,efi_memory_arena,node)->memory)<physical)l=list_next(l);
	if(l)list_insert(l,&arena->node);
	else list_obj_add(&domain->arenas,&arena->node);
	domain->arenas=list_first(domain->arenas);
	efi_inventory_unlock();
	domain->arena_generation++;
	efi_domain_memory_changed_locked(domain,EFI_MEMORY_MAPPING_ADDED);
	if(view)efi_arena_extra(domain,arena,view);
	return EFI_SUCCESS;
fail:
	destroy_arena(domain,arena);
	return EFI_OUT_OF_RESOURCES;
}

#define EFI_ARENA_BLOCK_PAGES (EFI_ARENA_BLOCK_SIZE/PAGE_SIZE)
/* Alternating free and used pages give a block its most runs. */
#define EFI_ARENA_BLOCK_RUNS (EFI_ARENA_BLOCK_PAGES/2)

bool efi_arena_block_claim=true;
unsigned efi_arena_claim_faults;
void(*efi_arena_claim_hook)(efi_arena_claim_stage stage);
void (*efi_arena_claim_range_hook)(
	enum efi_arena_claim_range_stage stage, uintn_t physical, size_t pages
);
unsigned int efi_arena_claim_double_return;

static void claim_range_report(
	enum efi_arena_claim_range_stage stage, uintn_t physical, size_t pages
)
{
	if (!efi_arena_claim_range_hook)
		return;
	efi_arena_claim_range_hook(stage, physical, pages);
	if (stage == EFI_ARENA_CLAIM_RANGE_RETURNED &&
		efi_arena_claim_double_return) {
		efi_arena_claim_double_return--;
		efi_arena_claim_range_hook(stage, physical, pages);
	}
}

static bool map_page(const uint64_t*map,size_t page){
	return map[page/64]>>(page%64)&1;
}

/* A claimed run's bookkeeping, or NULL (the run is released) if it cannot be had. */
static mm_pinned_region*wrap_claimed(uintn_t block,size_t first,size_t end){
	uintn_t physical = block + first * PAGE_SIZE;
	size_t pages = end - first;
	mm_pinned_region *region;

	claim_range_report(EFI_ARENA_CLAIM_RANGE_TAKEN, physical, pages);
	region = mm_pinned_adopt_claimed(physical, pages);
	if (!region) {
		claim_range_report(EFI_ARENA_CLAIM_RANGE_RETURNED, physical, pages);
		return NULL;
	}
	if (efi_arena_claim_faults) {
		efi_arena_claim_faults--;
		claim_range_report(EFI_ARENA_CLAIM_RANGE_RETURNED, physical, pages);
		mm_pinned_unref(region);
		return NULL;
	}
	return region;
}

/*
 * The map offered this range as part of an aligned block of free host RAM.
 * Splitting only the requested pages out of it hands the rest of the block back
 * to the host allocator, whose own unmovable pages (page tables, records, slabs)
 * then land between the loader's next allocations at addresses the same map still
 * calls conventional, and those fail. Keep the block's free pages instead, also
 * when the host has already taken some of them, however many runs they form; a
 * loader's later allocations in the block are then served from these arenas. They
 * return to the host with the Runtime, not when a later allocation of the loader
 * fails, so they are retained from the start.
 *
 * Every free page of the block leaves the allocator in one atomic step, so
 * nothing the claim itself or the host allocates meanwhile can take any of
 * them; bookkeeping is allocated only afterwards. Every run, the one holding
 * the request included, is then turned into an arena in one all-or-nothing
 * pass: if any run cannot get its bookkeeping the whole claim is undone, all
 * pages go back, and the caller falls back to claiming the request alone. A
 * request that is not entirely free still leaves the block's free pages
 * claimed. Returns whether the request's arena exists, in `view`.
 */
typedef enum claim_slot{
	CLAIM_REGION,
	CLAIM_ARENA,
}claim_slot;

/* Undo a claim; `consumed` is the slot whose adoption just failed and already released its run. */
static void unclaim(efi_domain*domain,void**slot,const claim_slot*kind,size_t count,size_t consumed){
	for(size_t i=0;i<count;i++){
		if(i==consumed)continue;
		if (kind[i] == CLAIM_ARENA) {
			efi_memory_arena *arena = slot[i];

			claim_range_report(
				EFI_ARENA_CLAIM_RANGE_RETURNED,
				mm_pinned_phys(arena->memory), arena->pages
			);
			arena->retained = false;
		} else {
			mm_pinned_region *region = slot[i];

			claim_range_report(
				EFI_ARENA_CLAIM_RANGE_RETURNED,
				mm_pinned_phys(region), mm_pinned_size(region) / PAGE_SIZE
			);
			mm_pinned_unref(region);
		}
	}
	efi_arenas_discard_empty_locked(domain);
}

static bool claim_block(
	efi_domain*domain,uintn_t address,size_t pages,uint32_t prot,uint32_t maximum,efi_arena_view*view
){
	uintn_t block=address&~(uintn_t)(EFI_ARENA_BLOCK_SIZE-1);
	/* A private Runtime pays for its memory and gets what it asks for. */
	if(!efi_arena_block_claim||domain->private||block<VIRT_USER_START||block+EFI_ARENA_BLOCK_SIZE>VIRT_USER_END||
		address+pages*PAGE_SIZE>block+EFI_ARENA_BLOCK_SIZE)return false;
	uint64_t map[EFI_ARENA_BLOCK_PAGES/64];
	/* A run is a region until its arena exists, then the arena. */
	void*slot[EFI_ARENA_BLOCK_RUNS];
	claim_slot kind[EFI_ARENA_BLOCK_RUNS]={0};
	size_t want=(address-block)/PAGE_SIZE,count=0,target=SIZE_MAX,seen=0;
	bool failed=false;
	if(!mm_page_range_claim_free(block,EFI_ARENA_BLOCK_PAGES,map))return false;
	for(size_t first=0,end;first<EFI_ARENA_BLOCK_PAGES;first=end){
		if(!map_page(map,first)){
			end=first+1;
			continue;
		}
		for(end=first;end<EFI_ARENA_BLOCK_PAGES&&map_page(map,end);end++);
		mm_pinned_region*region=wrap_claimed(block,first,end);
		if(!region){
			failed=true;
			continue;
		}
		if(want>=first&&want+pages<=end)target=count;
		slot[count++]=region;
	}
	if(failed){
		unclaim(domain,slot,kind,count,SIZE_MAX);
		return false;
	}
	for(size_t i=0;i<count;i++){
		efi_arena_view made;
		efi_status status;
		uintn_t physical = mm_pinned_phys(slot[i]);
		size_t pages = mm_pinned_size(slot[i]) / PAGE_SIZE;
		if(efi_arena_adopt_fail_at&&++seen==efi_arena_adopt_fail_at){
			/* Test knob: as if this run's arena could not be allocated. */
			mm_pinned_unref(slot[i]);
			if(efi_arena_claim_hook)efi_arena_claim_hook(EFI_ARENA_CLAIM_ADOPT_FAILED);
			status=EFI_OUT_OF_RESOURCES;
		}else status=adopt_range(domain,slot[i],i==target?pages:0,prot,maximum,true,&made);
		if(status!=EFI_SUCCESS){
			claim_range_report(
				EFI_ARENA_CLAIM_RANGE_RETURNED, physical, pages
			);
			unclaim(domain,slot,kind,count,i);
			return false;
		}
		slot[i]=made.extra;
		kind[i]=CLAIM_ARENA;
		if(i==target)*view=made;
	}
	return target!=SIZE_MAX;
}

efi_status efi_arena_grow_locked(
	efi_domain*domain,efi_allocate_type allocation,size_t pages,uintn_t address,
	uint32_t prot,uint32_t maximum,efi_arena_view*view
){
	if(domain->handoff==EFI_HANDOFF_VM)return allocation==allocate_address?EFI_NOT_FOUND:EFI_OUT_OF_RESOURCES;
	if(!pages||pages>SIZE_MAX/PAGE_SIZE)return EFI_OUT_OF_RESOURCES;
	mm_page_range_request request={
		.pages=pages,
		.minimum=VIRT_USER_START,
		.maximum=VIRT_USER_END-1,
		.alignment_pages=1,
		.policy=MM_PAGE_RANGE_FIRST,
	};
	if(allocation==allocate_address){
		if(address%PAGE_SIZE||address<VIRT_USER_START||address>=VIRT_USER_END||pages*PAGE_SIZE>VIRT_USER_END-address)return EFI_NOT_FOUND;
		request.minimum=address;
		request.maximum=address+pages*PAGE_SIZE-1;
		request.policy=MM_PAGE_RANGE_EXACT;
	}else{
		request.pages=MAX(pages,EFI_ARENA_GROWTH_PAGES);
		if(allocation==allocate_max_address){
			request.maximum=MIN(request.maximum,address);
			request.policy=MM_PAGE_RANGE_LAST;
		}
	}
	/* Claim the physical run before allocating record pages, so bookkeeping
	 * and the arena object cannot consume the caller's exact target. */
	mm_pinned_region*memory=NULL;
	if(allocation==allocate_address){
		if(claim_block(domain,address,pages,prot,maximum,view))return EFI_SUCCESS;
		memory=mm_pinned_alloc_range_compact(&request);
	}else memory=mm_pinned_alloc_range(&request);
	if(!memory&&request.pages!=pages){
		request.pages=pages;
		memory=mm_pinned_alloc_range(&request);
	}
	if(!memory)return allocation==allocate_address?EFI_NOT_FOUND:EFI_OUT_OF_RESOURCES;
	return adopt_range(domain,memory,pages,prot,maximum,false,view);
}

void efi_arenas_discard_empty_locked(efi_domain*domain){
	list*next;
	for(list*l=list_first(domain->arenas);l;l=next){
		next=list_next(l);
		container_val(arena,l,efi_memory_arena,node);
		if(arena->retained||arena->free_pages!=arena->pages)continue;
		if(efi_domain_unmap_views(domain,arena->memory))continue;
		efi_inventory_lock();
		list_obj_strip(&domain->arenas,&arena->node);
		efi_inventory_unlock();
		domain->arena_generation++;
		efi_domain_memory_changed_locked(domain,EFI_MEMORY_MAPPING_REVOKED);
		destroy_arena(domain,arena);
	}
}

int efi_arenas_revoke_locked(efi_domain*domain){
	while(domain->arenas){
		container_val(arena,list_first(domain->arenas),efi_memory_arena,node);
		int r=efi_domain_unmap_views(domain,arena->memory);
		if(r)return r;
		efi_inventory_lock();
		list_obj_strip(&domain->arenas,&arena->node);
		efi_inventory_unlock();
		domain->arena_generation++;
		efi_domain_memory_changed_locked(domain,EFI_MEMORY_MAPPING_REVOKED);
		destroy_arena(domain,arena);
	}
	return 0;
}

void efi_arenas_clear(efi_domain*domain){
	mutex_lock_uninterruptible(&domain->lock);
	while(domain->arenas){
		container_val(arena,list_first(domain->arenas),efi_memory_arena,node);
		efi_inventory_lock();
		list_obj_strip(&domain->arenas,&arena->node);
		efi_inventory_unlock();
		destroy_arena(domain,arena);
	}
	mutex_unlock(&domain->lock);
}

efi_page_record*efi_pool_record_locked(efi_domain*domain,uintn_t address){
	efi_arena_view view;
	if(address%PAGE_SIZE||!efi_arena_find_locked(domain,address,&view))return NULL;
	size_t first=(address-mm_pinned_phys(view.memory))/PAGE_SIZE;
	efi_page_record*record=efi_arena_record(&view,first);
	if(record->source!=EFI_ALLOCATION_POOL||record->first!=first||!record->length||record->length>view.pages-first)return NULL;
	return record;
}
