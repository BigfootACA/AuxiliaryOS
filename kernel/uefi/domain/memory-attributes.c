/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"memory-arena.h"
#include"memory-region.h"
#include<kernel/firmware/efi-memory-attribute.h>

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
	if(changed)efi_domain_memory_changed_locked(domain,EFI_MEMORY_MAPPING_UPDATED);
done:
	mutex_unlock(&domain->lock);
	return status;
}
