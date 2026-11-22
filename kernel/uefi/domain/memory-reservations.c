/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"memory-arena.h"
#include"memory-reservations.h"
#include<kernel/mm/memory.h>

#define EFI_RESERVATION_PAGE_LIMIT (1U<<20)

static uintn_t next_arena(efi_domain*domain,uintn_t cursor,uintn_t end){
	efi_arena_view view;
	efi_arena_primary(domain,&view);
	uintn_t base=mm_pinned_phys(view.memory);
	if(base>cursor&&base<end)end=base;
	for(list*node=list_first(domain->arenas);node;node=list_next(node)){
		container_val(arena,node,efi_memory_arena,node);
		base=mm_pinned_phys(arena->memory);
		if(base>cursor&&base<end)end=base;
	}
	return end;
}

efi_status efi_domain_reserve_ranges_locked(
	efi_domain*domain,const efi_memory_reservation*ranges,size_t count
){
	if(!domain||(!ranges&&count))return EFI_INVALID_PARAMETER;
	efi_status status=EFI_SUCCESS;
	size_t total_pages=0;
	if(domain->state!=EFI_DOMAIN_LIVE){status=EFI_ABORTED;goto done;}
	for(size_t index=0;index<count;index++){
		const efi_memory_reservation*range=&ranges[index];
		if(!range->pages||range->address%PAGE_SIZE||
			(range->type!=efi_reserved_memory_type&&range->type!=efi_bs_data)||
			range->pages>(UINTN_MAX-range->address)/PAGE_SIZE){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
		if(range->pages>EFI_RESERVATION_PAGE_LIMIT-total_pages){
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
		total_pages+=range->pages;
		uintn_t end=range->address+range->pages*PAGE_SIZE;
		for(uintn_t cursor=range->address;cursor<end;){
			efi_arena_view view;
			if(!efi_arena_find_locked(domain,cursor,&view)){
				memory_map host;
				if(range->type!=efi_reserved_memory_type||
					!mm_lookup_phy_map_item(&host,cursor)||
					host.type!=MEM_RESERVED||!host.flags.bits.nomap||
					host.base>cursor||host.size<=cursor-host.base){
					status=EFI_NOT_FOUND;
					goto done;
				}
				uintn_t host_end=cursor+MIN((uint64_t)(end-cursor),
					host.size-(cursor-host.base));
				cursor=next_arena(domain,cursor,host_end);
				continue;
			}
			uintn_t base=mm_pinned_phys(view.memory);
			size_t first=(cursor-base)/PAGE_SIZE;
			size_t pages=MIN((end-cursor)/PAGE_SIZE,view.pages-first);
			for(size_t offset=0;offset<pages;offset++){
				efi_page_record*record=efi_arena_record(&view,first+offset);
				efi_allocation_source source=record->source;
				if(source!=EFI_ALLOCATION_PAGES&&source!=EFI_ALLOCATION_RESERVED){
					status=EFI_NOT_FOUND;
					goto done;
				}
				if(source==EFI_ALLOCATION_PAGES&&record->type!=efi_bs_data&&
					record->type!=efi_loader_data){
					status=EFI_ACCESS_DENIED;
					goto done;
				}
			}
			cursor+=pages*PAGE_SIZE;
		}
	}
	bool changed=false;
	efi_inventory_lock();
	for(size_t index=0;index<count;index++){
		const efi_memory_reservation*range=&ranges[index];
		uintn_t end=range->address+range->pages*PAGE_SIZE;
		for(uintn_t cursor=range->address;cursor<end;){
			efi_arena_view view;
			if(!efi_arena_find_locked(domain,cursor,&view)){
				cursor=next_arena(domain,cursor,end);
				continue;
			}
			uintn_t base=mm_pinned_phys(view.memory);
			size_t first=(cursor-base)/PAGE_SIZE;
			size_t pages=MIN((end-cursor)/PAGE_SIZE,view.pages-first);
			for(size_t offset=0;offset<pages;offset++){
				efi_page_record*record=efi_arena_record(&view,first+offset);
				if(record->source==EFI_ALLOCATION_PAGES){
					record->source=EFI_ALLOCATION_RESERVED;
					changed=true;
				}
				if(record->type!=efi_reserved_memory_type&&record->type!=range->type){
					record->type=range->type;
					changed=true;
				}
			}
			cursor+=pages*PAGE_SIZE;
		}
	}
	efi_inventory_unlock();
	if(changed)efi_domain_memory_changed_locked(domain,EFI_MEMORY_MAPPING_UPDATED);
done:
	return status;
}

efi_status efi_domain_reserve_ranges(
	efi_domain*domain,const efi_memory_reservation*ranges,size_t count
){
	if(!domain)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	efi_status status=efi_domain_reserve_ranges_locked(domain,ranges,count);
	mutex_unlock(&domain->lock);
	return status;
}
