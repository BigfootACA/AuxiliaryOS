/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"memory-arena.h"
#include"memory-views.h"
#include<kernel/firmware/efi-domain.h>
#include<kernel/mm/pinned-range.h>
#include<kernel/mm/memory.h>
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

static void destroy_arena(efi_memory_arena*arena){
	if(!arena)return;
	if(arena->chunks)for(size_t i=0;i<arena->chunk_count;i++)if(arena->chunks[i])free_page(virt_to_page(arena->chunks[i]));
	mm_slab_free(arena->chunks);
	mm_pinned_unref(arena->memory);
	mm_slab_free(arena);
}

static efi_status grow_locked(
	efi_domain*domain,efi_allocate_type allocation,size_t pages,uintn_t address,uintn_t minimum,efi_arena_view*view
){
	if(!pages||pages>SIZE_MAX/PAGE_SIZE)return EFI_OUT_OF_RESOURCES;
	mm_page_range_request request={
		.pages=pages,
		.minimum=MAX((uintn_t)VIRT_USER_START,minimum),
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
	mm_pinned_region*memory;
	if(allocation==allocate_address)memory=mm_pinned_alloc_range_compact(&request);
	else memory=mm_pinned_alloc_range(&request);
	if(!memory&&request.pages!=pages){
		request.pages=pages;
		memory=mm_pinned_alloc_range(&request);
	}
	if(!memory)return allocation==allocate_address?EFI_NOT_FOUND:EFI_OUT_OF_RESOURCES;
	efi_memory_arena*arena=mm_slab_alloc_flags(sizeof(*arena),0);
	if(!arena){
		mm_pinned_unref(memory);
		return EFI_OUT_OF_RESOURCES;
	}
	*arena=(efi_memory_arena){.memory=memory};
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
	if(efi_domain_map_views(domain,memory,EFI_PRIVATE_RAM_ACCESS))goto fail;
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
	efi_arena_extra(domain,arena,view);
	return EFI_SUCCESS;
fail:
	destroy_arena(arena);
	return EFI_OUT_OF_RESOURCES;
}

efi_status efi_arena_grow_locked(efi_domain*domain,efi_allocate_type allocation,size_t pages,uintn_t address,efi_arena_view*view){
	return grow_locked(domain,allocation,pages,address,0,view);
}

/* RAM below 4 GiB stays with the host: 32-bit scanout buffers and low
 * configuration tables are allocated from it on demand. */
#define EFI_RESERVE_ALL_MINIMUM UINT64_C(0x100000000)

int efi_domain_reserve(efi_domain*domain,size_t pages){
	size_t chunk=EFI_ARENA_RESERVE_PAGES;
	int r=0;
	if(!domain||!pages)return EINVAL;
	bool all=pages==EFI_DOMAIN_RESERVE_ALL;
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state!=EFI_DOMAIN_LIVE)r=ECANCELED;
	while(!r&&pages){
		efi_arena_view view;
		if(all){
			/* Arena records come from host RAM too: recount every round. */
			size_t free=mm_page_free_count();
			if(free<=EFI_DOMAIN_HOST_MARGIN_PAGES+EFI_ARENA_GROWTH_PAGES)break;
			pages=free-EFI_DOMAIN_HOST_MARGIN_PAGES;
		}
		size_t want=MIN(chunk,pages);
		uintn_t minimum=all?(uintn_t)EFI_RESERVE_ALL_MINIMUM:0;
		if(grow_locked(domain,allocate_any_pages,want,0,minimum,&view)!=EFI_SUCCESS){
			/* Fall back to smaller runs on fragmented memory. */
			if(want>EFI_ARENA_GROWTH_PAGES)chunk=want/2;
			else if(all)break;
			else r=ENOMEM;
			continue;
		}
		view.extra->retained=true;
		pages-=MIN(pages,view.pages);
	}
	if(!r){
		domain->reserved_map=true;
		domain->memory_generation++;
	}
	mutex_unlock(&domain->lock);
	return r;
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
		destroy_arena(arena);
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
		destroy_arena(arena);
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
		destroy_arena(arena);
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
