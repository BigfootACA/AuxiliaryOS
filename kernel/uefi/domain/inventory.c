/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"domain-private.h"
#include"physical-map-private.h"
#include"memory-region.h"
#include"memory-arena.h"

static spinlock inventory_lock=spinlock_initiator;
REGISTER_MM_INVENTORY_LOCK(efi_domains,&inventory_lock);
static list*inventory_domains;
static uint64_t inventory_generation;

void efi_inventory_lock(void){
	mm_inventory_write_begin();
	spinlock_lock(&inventory_lock);
}

void efi_inventory_unlock(void){
	/* Every Runtime page ownership change passes through here. */
	__atomic_add_fetch(&inventory_generation,1,__ATOMIC_RELEASE);
	spinlock_unlock(&inventory_lock);
	mm_inventory_write_end();
}

uint64_t efi_inventory_generation(void){
	return __atomic_load_n(&inventory_generation,__ATOMIC_ACQUIRE);
}

void efi_inventory_add(efi_domain*domain){
	efi_inventory_lock();
	list_obj_add(&inventory_domains,&domain->inventory);
	domain->inventoried=true;
	efi_inventory_unlock();
}

void efi_inventory_remove(efi_domain*domain){
	if(!domain->inventoried)return;
	efi_inventory_lock();
	list_obj_strip(&inventory_domains,&domain->inventory);
	domain->inventoried=false;
	efi_inventory_unlock();
}

static void overlay(
	efi_domain*viewer,efi_domain*domain,const memory_map*range,efi_map_capture_cursor cursor,
	uintn_t start,size_t size,efi_memory_type type,uint32_t prot,const efi_arena_view*view
){
	uintn_t first=MAX(start,range->base),last=MIN(start+size,range->base+range->size);
	if(first>=last)return;
	size_t skip=(first-range->base)/PAGE_SIZE;
	while(skip){
		size_t count=0;
		if(!efi_map_capture_next(&cursor,skip,&count))return;
		skip-=count;
	}
	for(uintn_t address=first;address<last;){
		size_t count=0;
		efi_map_page_snapshot*pages=efi_map_capture_next(&cursor,(last-address)/PAGE_SIZE,&count);
		if(!pages)return;
		for(size_t i=0;i<count;i++){
			efi_map_page_snapshot*page=pages+i;
			page->overlaid=true;
			if(!view){
				page->type=type;
				page->prot=prot;
				continue;
			}
			const efi_page_record*record=efi_arena_record(view,(address-start)/PAGE_SIZE+i);
			if(record->source==EFI_ALLOCATION_FREE){
				page->type=viewer==domain?efi_conventional_memory:efi_reserved_memory_type;
				page->prot=VM_READ|VM_WRITE|VM_EXEC;
			}else{
				page->type=record->type;
				/* Allocation attributes stay conservative for mixed PE sections. */
				page->prot=record->source==EFI_ALLOCATION_IMAGE?efi_allocation_prot(record->type):record->prot;
			}
		}
		address+=count*PAGE_SIZE;
	}
}

void efi_inventory_capture_range(efi_domain*viewer,const memory_map*range,efi_map_capture_cursor cursor){
	for(list*l=list_first(inventory_domains);l;l=list_next(l)){
		container_val(domain,l,efi_domain,inventory);
		for(list*n=list_first(domain->regions);n;n=list_next(n)){
			container_val(region,n,efi_memory_region,node);
			overlay(viewer,domain,range,cursor,mm_pinned_phys(region->memory),mm_pinned_size(region->memory),region->type,region->prot,NULL);
		}
		efi_arena_view view;
		for(list*n=list_first(domain->arenas);n;n=list_next(n)){
			container_val(arena,n,efi_memory_arena,node);
			efi_arena_extra(domain,arena,&view);
			overlay(
				viewer,domain,range,cursor,mm_pinned_phys(view.memory),view.pages*PAGE_SIZE,
				efi_reserved_memory_type,0,&view
			);
		}
		efi_arena_primary(domain,&view);
		overlay(
			viewer,domain,range,cursor,mm_pinned_phys(domain->memory),domain->pages*PAGE_SIZE,
			efi_reserved_memory_type,0,&view
		);
	}
}
