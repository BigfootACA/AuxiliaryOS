/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"domain-private.h"
#include"physical-map-private.h"
#include"memory-region.h"

static spinlock inventory_lock=spinlock_initiator;
static list*inventory_domains;

void efi_inventory_lock(void){
	mm_inventory_write_begin();
	spinlock_lock(&inventory_lock);
}

void efi_inventory_unlock(void){
	spinlock_unlock(&inventory_lock);
	mm_inventory_write_end();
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

void efi_inventory_capture_pages(efi_domain*viewer,uintn_t physical,efi_map_page_snapshot*pages,size_t count){
	uintn_t end=physical+count*PAGE_SIZE;
	spinlock_lock(&inventory_lock);
	for(list*l=list_first(inventory_domains);l;l=list_next(l)){
		container_val(domain,l,efi_domain,inventory);
		for(list*n=list_first(domain->regions);n;n=list_next(n)){
			container_val(region,n,efi_memory_region,node);
			uintn_t start=mm_pinned_phys(region->memory),limit=start+mm_pinned_size(region->memory);
			for(uintn_t address=MAX(start,physical);address<MIN(limit,end);address+=PAGE_SIZE){
				efi_map_page_snapshot*page=&pages[(address-physical)/PAGE_SIZE];
				page->overlaid=true;
				page->type=region->type;
				page->prot=region->prot;
			}
		}
		uintn_t base=mm_pinned_phys(domain->memory),limit=base+domain->pages*PAGE_SIZE;
		if(base>=end||limit<=physical)continue;
		uintn_t first=MAX(base,physical),last=MIN(limit,end);
		for(uintn_t address=first;address<last;address+=PAGE_SIZE){
			const efi_page_record*record=&domain->records[(address-base)/PAGE_SIZE];
			efi_map_page_snapshot*page=&pages[(address-physical)/PAGE_SIZE];
			page->overlaid=true;
			if(record->source==EFI_ALLOCATION_FREE){
				page->type=viewer==domain?efi_conventional_memory:efi_reserved_memory_type;
				page->prot=VM_READ|VM_WRITE|VM_EXEC;
			}else{
				page->type=record->type;
				/* GetMemoryMap describes image allocation extents. Section PTE
				 * protection cannot imply RO/XP for the complete image. */
				page->prot=record->source==EFI_ALLOCATION_IMAGE?efi_allocation_prot(record->type):record->prot;
			}
		}
	}
	spinlock_unlock(&inventory_lock);
}
