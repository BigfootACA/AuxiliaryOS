/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"memory-arena.h"
#include"memory-region.h"
#include<kernel/firmware/efi-memory-attribute.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/memory.h>

static efi_status range_valid(uint64_t address,uint64_t size){
	if(!size)return EFI_INVALID_PARAMETER;
	if(address>UINTN_MAX||size>SIZE_MAX||size>UINTN_MAX-address)return EFI_UNSUPPORTED;
	return EFI_SUCCESS;
}

static efi_status owned_range_locked(efi_domain*domain,uintn_t address,size_t size,bool changing){
	uintn_t end=address+size;
	while(address<end){
		efi_arena_view view;
		if(efi_arena_find_locked(domain,address,&view)){
			uintn_t base=mm_pinned_phys(view.memory),next=MIN(end,base+view.pages*PAGE_SIZE);
			if(changing)for(uintn_t page=address;page<next;page+=PAGE_SIZE){
				efi_allocation_source source=efi_arena_record(&view,(page-base)/PAGE_SIZE)->source;
				if(source!=EFI_ALLOCATION_PAGES&&source!=EFI_ALLOCATION_POOL&&source!=EFI_ALLOCATION_IMAGE)return EFI_ACCESS_DENIED;
			}
			address=next;
			continue;
		}
		uintn_t next=address;
		for(list*l=list_first(domain->regions);l;l=list_next(l)){
			container_val(region,l,efi_memory_region,node);
			uintn_t base=mm_pinned_phys(region->memory);
			if(address<base||address-base>=mm_pinned_size(region->memory))continue;
			if(changing)return EFI_ACCESS_DENIED;
			next=MIN(end,base+mm_pinned_size(region->memory));
			break;
		}
		if(next==address)return changing?EFI_ACCESS_DENIED:EFI_UNSUPPORTED;
		address=next;
	}
	return EFI_SUCCESS;
}

efi_status efi_domain_get_memory_attributes(efi_domain*domain,uint64_t address,uint64_t size,uint64_t*attributes){
	if(!domain||!attributes)return EFI_INVALID_PARAMETER;
	efi_status status=range_valid(address,size);
	if(status!=EFI_SUCCESS)return status;
	mutex_lock_uninterruptible(&domain->lock);
	uint32_t prot=0;
	if(domain->state!=EFI_DOMAIN_LIVE)status=EFI_ABORTED;
	else if((status=owned_range_locked(domain,address,size,false))==EFI_SUCCESS){
		int error=mm_get_pinned_protection(domain->mm,address,size,&prot);
		if(error)status=error==EXDEV?EFI_NO_MAPPING:EFI_UNSUPPORTED;
		else if(!(prot&VM_READ)&&(prot&(VM_WRITE|VM_EXEC)))status=EFI_UNSUPPORTED;
		else{
			*attributes=0;
			if(!(prot&VM_READ))*attributes|=EFI_MEMORY_RP;
			if(!(prot&VM_WRITE))*attributes|=EFI_MEMORY_RO;
			if(!(prot&VM_EXEC))*attributes|=EFI_MEMORY_XP;
		}
	}
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_check_owned(efi_domain*domain,uint64_t address,uint64_t size){
	if(!domain)return EFI_INVALID_PARAMETER;
	efi_status status=range_valid(address,size);
	if(status!=EFI_SUCCESS)return status;
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state!=EFI_DOMAIN_LIVE)status=EFI_ABORTED;
	else status=owned_range_locked(domain,address,size,false);
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_update_memory_attributes(
	efi_domain*domain,uint64_t address,uint64_t size,uint64_t attributes,efi_memory_attribute_change change
){
	if(!domain||change>EFI_MEMORY_ATTRIBUTE_REPLACE)return EFI_INVALID_PARAMETER;
	if(attributes&~(EFI_MEMORY_RO|EFI_MEMORY_RP|EFI_MEMORY_XP))return EFI_INVALID_PARAMETER;
	efi_status status=range_valid(address,size);
	if(status!=EFI_SUCCESS)return status;
	if((address|size)%PAGE_SIZE)return EFI_UNSUPPORTED;
	uint32_t mask=0;
	if(attributes&EFI_MEMORY_RO)mask|=VM_WRITE;
	if(attributes&EFI_MEMORY_RP)mask|=VM_READ;
	if(attributes&EFI_MEMORY_XP)mask|=VM_EXEC;
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state!=EFI_DOMAIN_LIVE){
		status=EFI_ABORTED;
		goto done;
	}
	if((status=owned_range_locked(domain,address,size,true))!=EFI_SUCCESS)goto done;
	bool changed=false;
	uint32_t set=change==EFI_MEMORY_ATTRIBUTE_CLEAR?mask:0,clear=change==EFI_MEMORY_ATTRIBUTE_SET?mask:0;
	if(change==EFI_MEMORY_ATTRIBUTE_REPLACE)set=(VM_READ|VM_WRITE|VM_EXEC)&~mask,clear=mask;
	/* Capture cannot observe new page permissions with old EFI inventory. */
	mm_inventory_update_begin();
	int error=mm_update_pinned_protection(domain->mm,address,size,set,clear,&changed);
	if(error){
		if(error==ENOTSUP||error==ENOENT||error==EFAULT)status=EFI_UNSUPPORTED;
		else if(error==EBUSY)status=EFI_ACCESS_DENIED;
		else status=EFI_OUT_OF_RESOURCES;
	}
	else if(changed){
		efi_inventory_lock();
		for(uintn_t page=address;page<address+size;page+=PAGE_SIZE){
			efi_arena_view view;
			(void)efi_arena_find_locked(domain,page,&view);
			efi_page_record*record=efi_arena_record(&view,(page-mm_pinned_phys(view.memory))/PAGE_SIZE);
			record->prot=(record->prot|set)&~clear;
		}
		efi_inventory_unlock();
	}
	mm_inventory_update_end();
	/* Newly executable pages must not run stale instructions. */
	if(changed&&(set&VM_EXEC))cache_inv_ins((void*)mm_phys_to_virt(address),size);
	if(changed)efi_domain_memory_changed_locked(domain,EFI_MEMORY_MAPPING_UPDATED);
done:
	mutex_unlock(&domain->lock);
	return status;
}

static bool cache_type(uint64_t cache,efi_page_cache*type){
	switch(cache){
		case EFI_MEMORY_UC:*type=EFI_PAGE_CACHE_UC;return true;
		case EFI_MEMORY_WC:*type=EFI_PAGE_CACHE_WC;return true;
		case EFI_MEMORY_WT:*type=EFI_PAGE_CACHE_WT;return true;
		case EFI_MEMORY_WB:*type=EFI_PAGE_CACHE_WB;return true;
		default:return false;
	}
}

static const efi_page_record*page_record_locked(efi_domain*domain,uintn_t address){
	efi_arena_view view;
	if(!efi_arena_find_locked(domain,address,&view))return NULL;
	const efi_page_record*record=efi_arena_record(&view,(address-mm_pinned_phys(view.memory))/PAGE_SIZE);
	return record->source==EFI_ALLOCATION_FREE?NULL:record;
}

bool efi_domain_cache_hinted_locked(efi_domain*domain,uintn_t base,uintn_t end){
	for(unsigned i=0;i<domain->cache_hint_count;i++)
		if(domain->cache_hints[i].base<end&&base<domain->cache_hints[i].end)return true;
	return false;
}

efi_page_cache efi_domain_page_cache_locked(efi_domain*domain,uintn_t address){
	address&=~(uintn_t)(PAGE_SIZE-1);
	if(!efi_domain_cache_hinted_locked(domain,address,address+PAGE_SIZE))return EFI_PAGE_CACHE_WB;
	const efi_page_record*record=page_record_locked(domain,address);
	return record?(efi_page_cache)__atomic_load_n(&record->cache,__ATOMIC_RELAXED):EFI_PAGE_CACHE_WB;
}

/* Forgets hints whose pages all went back to write-back (freeing a page
 * resets its record), then covers [base,end) too; false when all are in use. */
static bool hint_locked(efi_domain*domain,uintn_t base,uintn_t end){
	unsigned kept=0;
	for(unsigned i=0;i<domain->cache_hint_count;i++){
		efi_cache_hint hint=domain->cache_hints[i];
		bool live=false;
		for(uintn_t page=hint.base;!live&&page<hint.end;page+=PAGE_SIZE){
			const efi_page_record*record=page_record_locked(domain,page);
			live=record&&__atomic_load_n(&record->cache,__ATOMIC_RELAXED)!=EFI_PAGE_CACHE_WB;
		}
		if(!live)continue;
		if(hint.base<=end&&base<=hint.end){
			base=MIN(base,hint.base);
			end=MAX(end,hint.end);
			continue;
		}
		domain->cache_hints[kept++]=hint;
	}
	domain->cache_hint_count=kept;
	if(kept>=EFI_DOMAIN_CACHE_HINTS)return false;
	domain->cache_hints[domain->cache_hint_count++]=(efi_cache_hint){base,end};
	return true;
}

efi_status efi_domain_set_memory_cache(efi_domain*domain,uint64_t address,uint64_t size,uint64_t cache){
	efi_page_cache type;
	if(!domain)return EFI_INVALID_PARAMETER;
	if(!cache_type(cache,&type))return EFI_UNSUPPORTED;
	efi_status status=range_valid(address,size);
	if(status!=EFI_SUCCESS)return status;
	if((address|size)%PAGE_SIZE)return EFI_UNSUPPORTED;
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state!=EFI_DOMAIN_LIVE){
		status=EFI_ABORTED;
		goto done;
	}
	if((status=owned_range_locked(domain,address,size,true))!=EFI_SUCCESS)goto done;
	if(type!=EFI_PAGE_CACHE_WB&&!hint_locked(domain,address,address+size)){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	/* The memory type is not part of the map a loader reads (attributes
	 * are capabilities), so neither the inventory nor the MapKey moves:
	 * a loader may retype its buffer between GetMemoryMap and EBS. */
	bool changed=false;
	for(uintn_t page=address;page<address+size;page+=PAGE_SIZE){
		efi_arena_view view;
		(void)efi_arena_find_locked(domain,page,&view);
		efi_page_record*record=efi_arena_record(&view,(page-mm_pinned_phys(view.memory))/PAGE_SIZE);
		if(__atomic_load_n(&record->cache,__ATOMIC_RELAXED)!=type){
			__atomic_store_n(&record->cache,(uint8_t)type,__ATOMIC_RELAXED);
			changed=true;
		}
	}
	/* No line cached under the old type may later be written back over
	 * what a device or an uncached access stored. */
	cache_wb_inv_data((void*)mm_phys_to_virt(address),size);
	if(changed)efi_domain_cache_changed_locked(domain);
done:
	mutex_unlock(&domain->lock);
	return status;
}

void efi_domain_reset_memory_cache(efi_domain*domain){
	if(!domain)return;
	mutex_lock_uninterruptible(&domain->lock);
	bool changed=false;
	for(unsigned i=0;i<domain->cache_hint_count;i++){
		const efi_cache_hint*hint=&domain->cache_hints[i];
		for(uintn_t page=hint->base;page<hint->end;page+=PAGE_SIZE){
			efi_arena_view view;
			if(!efi_arena_find_locked(domain,page,&view))continue;
			efi_page_record*record=efi_arena_record(&view,(page-mm_pinned_phys(view.memory))/PAGE_SIZE);
			if(__atomic_load_n(&record->cache,__ATOMIC_RELAXED)==EFI_PAGE_CACHE_WB)continue;
			__atomic_store_n(&record->cache,(uint8_t)EFI_PAGE_CACHE_WB,__ATOMIC_RELAXED);
			changed=true;
		}
	}
	/* Lines a write-back alias filled meanwhile must not mask what an
	 * uncached access or a device stored. */
	for(unsigned i=0;changed&&i<domain->cache_hint_count;i++)
		cache_wb_inv_data((void*)mm_phys_to_virt(domain->cache_hints[i].base),domain->cache_hints[i].end-domain->cache_hints[i].base);
	domain->cache_hint_count=0;
	/* Called inside ExitBootServices after the MapKey check: keep it. */
	if(changed)efi_domain_cache_changed_locked(domain);
	mutex_unlock(&domain->lock);
}
