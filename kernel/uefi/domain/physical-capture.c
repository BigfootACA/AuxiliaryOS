/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"domain-private.h"
#include"physical-map-private.h"
#include<kernel/mm/unusable.h>
#include<kernel/mm/page.h>

mutex efi_map_snapshot_lock=mutex_initiator("efi-physical-map");
memory_map efi_map_snapshot_ranges[MEM_MAP_MAX];
efi_map_capture_chunk*efi_map_snapshot_chunks;
static efi_map_capture_chunk*last_chunk;
static size_t capture_pages;
static bool prepared;

static int ram_pages(size_t*pages){
	size_t ranges=0,total=0;
	int r=mm_inventory_copy_map(efi_map_snapshot_ranges,ARRAY_SIZE(efi_map_snapshot_ranges),&ranges);
	if(r)return r;
	for(size_t i=0;i<ranges;i++){
		const memory_map*range=&efi_map_snapshot_ranges[i];
		if(range->type!=MEM_KERNEL&&range->type!=MEM_HEAP)continue;
		if(range->base%PAGE_SIZE||range->size%PAGE_SIZE||range->size/PAGE_SIZE>SIZE_MAX-total)return EOVERFLOW;
		total+=(size_t)(range->size/PAGE_SIZE);
	}
	*pages=total;
	return 0;
}

static int reserve_pages(size_t pages){
	efi_map_capture_chunk*first=NULL,*last=NULL;
	size_t added=0;
	if(pages<=capture_pages)return 0;
	while(pages-capture_pages>added){
		efi_map_capture_chunk*chunk=mm_slab_alloc_flags(sizeof(*chunk),0);
		if(!chunk){
			while(first){
				efi_map_capture_chunk*next=first->next;
				mm_slab_free(first);
				first=next;
			}
			return ENOMEM;
		}
		chunk->next=NULL;
		if(last)last->next=chunk;
		else first=chunk;
		last=chunk;
		if(SIZE_MAX-capture_pages-added<EFI_MAP_CAPTURE_CHUNK_PAGES){
			while(first){
				efi_map_capture_chunk*next=first->next;
				mm_slab_free(first);
				first=next;
			}
			return EOVERFLOW;
		}
		added+=EFI_MAP_CAPTURE_CHUNK_PAGES;
	}
	if(last_chunk)last_chunk->next=first;
	else efi_map_snapshot_chunks=first;
	last_chunk=last;
	capture_pages+=added;
	return 0;
}

static int prepare_ram_map(const memory_map*incoming){
	size_t pages;
	int r;
	bool active=__atomic_load_n(&prepared,__ATOMIC_ACQUIRE);
	if(incoming&&!active)return 0;
	if(!incoming&&active)return 0;
	if(mutex_trylock(&efi_map_snapshot_lock))return EBUSY;
	r=ram_pages(&pages);
	if(!r){
		size_t extra=incoming?(size_t)(incoming->size/PAGE_SIZE):0;
		if(extra>SIZE_MAX-pages)r=EOVERFLOW;
		else r=reserve_pages(pages+extra);
	}
	if(!r)__atomic_store_n(&prepared,true,__ATOMIC_RELEASE);
	mutex_unlock(&efi_map_snapshot_lock);
	return r;
}

REGISTER_MM_MAP_RESERVER(efi_capture,prepare_ram_map);

int efi_map_capture_prepare(void){
	if(__atomic_load_n(&prepared,__ATOMIC_ACQUIRE))return 0;
	/* Serialize activation with RAM preflight/commit so no concurrent bank is missed. */
	return mm_map_reservation_prepare(prepare_ram_map);
}

efi_map_page_snapshot*efi_map_capture_next(efi_map_capture_cursor*cursor,size_t remaining,size_t*count){
	if(cursor->offset==EFI_MAP_CAPTURE_CHUNK_PAGES){
		cursor->chunk=cursor->chunk->next;
		cursor->offset=0;
	}
	if(!cursor->chunk){
		*count=0;
		return NULL;
	}
	*count=MIN(remaining,EFI_MAP_CAPTURE_CHUNK_PAGES-cursor->offset);
	efi_map_page_snapshot*pages=&cursor->chunk->pages[cursor->offset];
	cursor->offset+=*count;
	return pages;
}

int efi_map_capture(efi_domain*viewer,size_t*ranges){
	int r=mm_inventory_copy_map_locked(efi_map_snapshot_ranges,ARRAY_SIZE(efi_map_snapshot_ranges),ranges);
	if(r)return r;
	efi_map_capture_cursor cursor={.chunk=efi_map_snapshot_chunks};
	for(size_t i=0;i<*ranges;i++){
		const memory_map*range=&efi_map_snapshot_ranges[i];
		if(range->type!=MEM_HEAP&&range->type!=MEM_KERNEL)continue;
		if(range->base%PAGE_SIZE||range->size%PAGE_SIZE||range->base>UINTN_MAX-range->size)return EINVAL;
		efi_map_capture_cursor first=cursor;
		/* Early metadata can span bitmap holes inside one MEM_KERNEL
		 * stretch. Only the unmarked runs belong to this kernel. */
		uintn_t usable=range->base,usable_end=range->base;
		uintn_t execute_end=range->base;
		bool executable=false;
		for(uintn_t address=range->base;address<range->base+range->size;){
			size_t count=0;
			mm_physical_use uses[EFI_MAP_CAPTURE_CHUNK_PAGES];
			efi_map_page_snapshot*pages=efi_map_capture_next(&cursor,(range->base+range->size-address)/PAGE_SIZE,&count);
			if(!pages)return ENOSPC;
			if(range->type==MEM_HEAP)mm_inventory_page_uses_locked(address,uses,count);
			for(size_t page=0;page<count;page++){
				mm_physical_use use=range->type==MEM_HEAP?uses[page]:MM_PHYSICAL_KERNEL;
				pages[page]=(efi_map_page_snapshot){.use=use};
				if(range->type==MEM_KERNEL){
					uintn_t physical=address+page*PAGE_SIZE;
					if(physical>=usable_end){
						usable=physical;
						size_t length=mm_unmarked_next(&usable,range->base+range->size);
						usable_end=usable+length;
					}
					if(physical<usable){
						pages[page].use=MM_PHYSICAL_UNMANAGED;
						continue;
					}
					if(physical>=execute_end){
						size_t span=mm_inventory_kernel_execute_span_locked(physical,range->base+range->size-physical,&executable);
						if(!span||span%PAGE_SIZE||span>range->base+range->size-physical)return EINVAL;
						execute_end=physical+span;
					}
					pages[page].kernel_executable=executable;
				}
			}
			address+=count*PAGE_SIZE;
		}
		efi_inventory_capture_range(viewer,range,first);
	}
	return 0;
}
