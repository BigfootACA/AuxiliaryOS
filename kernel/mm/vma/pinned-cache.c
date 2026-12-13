/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"vma-private.h"
#include<kernel/mm/inventory.h>

int mm_map_pinned_cached_page(mm_struct*mm,uintn_t address,mm_pinned_region*region,size_t offset,uint32_t prot){
	if(!mm||!region||(address|offset)%PAGE_SIZE||!prot||(prot&~(VM_READ|VM_WRITE|VM_EXEC)))return EINVAL;
	if(address<VIRT_USER_START||address>=VIRT_USER_END||PAGE_SIZE>VIRT_USER_END-address)return EINVAL;
	if(offset>mm_pinned_size(region)||PAGE_SIZE>mm_pinned_size(region)-offset)return EINVAL;
	vm_area*area=NULL;
	mm_pinned_region*old=NULL;
	list**room=NULL,**retired=NULL;
	bool fresh=false;
	int error=0;
	mm_invalidation range={0};
	/* The bucket array may be large: allocate it before taking the lock. */
	spinlock_lock(&mm->lock);
	size_t buckets=cache_areas_need_room(mm)?MAX(mm->cache_areas.nbuckets*2,(size_t)64):0;
	spinlock_unlock(&mm->lock);
	if(buckets&&!(room=zalloc(buckets*sizeof(*room))))return ENOMEM;
	spinlock_lock(&mm->lock);
	area=find_area_locked(mm,address);
	if(area){
		if(!(area->flags&VM_PINNED_CACHE)||area->start!=address||area->end!=address+PAGE_SIZE||area->prot){
			error=EEXIST;
			goto done;
		}
	}else{
		if(cache_areas_need_room(mm)){
			if(!room||buckets!=MAX(mm->cache_areas.nbuckets*2,(size_t)64)){
				error=EAGAIN;
				goto done;
			}
			retired=grow_cache_areas_locked(mm,room);
			room=NULL;
		}
		area=alloc_area_locked();
		if(!area){
			error=ENOMEM;
			goto done;
		}
		fresh=true;
	}
	error=mm_notify_begin_locked(mm,&range,address,address+PAGE_SIZE,MM_INVALIDATE_POPULATE);
	if(error)goto done;
	error=mmu_map_virt_to_phy(
		mm->root,address,mm_pinned_phys_at(region,offset),PAGE_SIZE,
		prot_to_type(prot),prot_to_flags(prot)
	);
	if(error)goto done;
	old=area->pinned;
	area->start=address;
	area->end=address+PAGE_SIZE;
	area->prot=prot;
	area->flags=VM_SHARED|VM_PINNED|VM_PINNED_CACHE;
	area->offset=offset;
	area->pinned=mm_pinned_ref(region);
	if(fresh)insert_cache_area_locked(mm,area);
	mm_mapped_pages_add_area(mm,area,1);
	arch_flush_tlb_after_map(address);
done:
	mm_notify_end_locked(&range);
	spinlock_unlock(&mm->lock);
	if(error&&fresh)free(area);
	mm_pinned_unref(old);
	free(room);
	free(retired);
	/* Another mapping grew the table first; size it again. */
	if(error==EAGAIN)return mm_map_pinned_cached_page(mm,address,region,offset,prot);
	return error;
}

int mm_invalidate_pinned_cache(mm_struct*mm){
	if(!mm)return EINVAL;
	int error=0;
	bool present=false;
	mm_invalidation range={0};
	spinlock_lock(&mm->lock);
	for(size_t i=0;i<mm->cache_areas.nbuckets;i++)for(list*node=mm->cache_areas.buckets[i];node;node=list_next(node)){
		container_val(area,node,vm_area,node);
		if(!area->prot)continue;
		uint8_t level=0;
		table_desc*entry=mmu_lookup_map_in(mm->root,area->start,&level);
		if(!table_desc_present(entry)||level!=MMU_LAST_LEVEL||!area->pinned||area->end-area->start!=PAGE_SIZE){
			error=EFAULT;
			goto done;
		}
		uintn_t physical=mm_pinned_phys_at(area->pinned,area->offset);
		if(ADDR_FROM_PAGE(entry->page)!=physical){
			error=EFAULT;
			goto done;
		}
		present=true;
	}
	if(!present)goto done;
	if((error=mm_notify_begin_locked(mm,&range,VIRT_USER_START,VIRT_USER_END,MM_INVALIDATE_UNMAP)))goto done;
#if defined(HAVE_mmu_clear_page_leaf_deferred)
	mm_inventory_update_begin();
#endif
	for(size_t i=0;i<mm->cache_areas.nbuckets;i++)for(list*node=mm->cache_areas.buckets[i];node;node=list_next(node)){
		container_val(area,node,vm_area,node);
		if(!area->prot)continue;
		uint8_t level=0;
		table_desc*entry=mmu_lookup_map_in(mm->root,area->start,&level);
		/* Retire just the leaf. Its parent tables and the VMA remain owned
		 * by this address space, ready for a later translation generation. */
#if defined(HAVE_mmu_clear_page_leaf_deferred)
		mmu_clear_page_leaf_deferred(entry);
#else
		mmu_free_item_rec(entry,level);
#endif
		area->prot=0;
		mm_mapped_pages_sub_area(mm,area,1);
	}
#if defined(HAVE_mmu_clear_page_leaf_deferred)
	arch_flush_tlb_all();
	mm_inventory_update_end();
#endif
done:
	mm_notify_end_locked(&range);
	spinlock_unlock(&mm->lock);
	return error;
}
