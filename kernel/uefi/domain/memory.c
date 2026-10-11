/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"domain-private.h"

bool efi_allocation_type_valid(efi_memory_type type){
	uint32_t value=(uint32_t)type;
	if(value>=efi_max_memory_type&&value<0x70000000U)return false;
	return type!=efi_conventional_memory&&type!=efi_persistent_memory;
}

uint32_t efi_allocation_prot(efi_memory_type type){
	uint32_t prot=VM_READ|VM_WRITE;
	if(type==efi_loader_code||type==efi_bs_code||type==efi_rs_code)prot|=VM_EXEC;
	return prot;
}

static bool free_range(const efi_domain*domain,size_t first,size_t pages){
	if(first>domain->pages||pages>domain->pages-first)return false;
	for(size_t i=0;i<pages;i++)if(domain->records[first+i].source!=EFI_ALLOCATION_FREE)return false;
	return true;
}

efi_status efi_allocate_locked(
	efi_domain*domain,efi_allocate_type allocation,efi_memory_type type,size_t pages,
	efi_allocation_source source,uint32_t prot,uintn_t*address
){
	size_t first=SIZE_MAX;
	uintn_t base=mm_pinned_phys(domain->memory),physical;
	int r;
	if(domain->state!=EFI_DOMAIN_LIVE)return EFI_ABORTED;
	if(!pages||!address||(uint32_t)allocation>=allocate_max||!efi_allocation_type_valid(type))return EFI_INVALID_PARAMETER;
	if(prot&~(VM_READ|VM_WRITE|VM_EXEC))return EFI_INVALID_PARAMETER;
	if(pages>domain->pages||pages>domain->free_pages)return EFI_OUT_OF_RESOURCES;
	if(allocation==allocate_address){
		if(*address<base||*address%PAGE_SIZE)return EFI_NOT_FOUND;
		first=(*address-base)/PAGE_SIZE;
		if(!free_range(domain,first,pages))return EFI_NOT_FOUND;
	}else if(allocation==allocate_max_address){
		for(size_t i=domain->pages-pages+1;i>0;i--){
			size_t candidate=i-1;
			uintn_t last=base+(candidate+pages)*PAGE_SIZE-1;
			if(last<=*address&&free_range(domain,candidate,pages)){
				first=candidate;
				break;
			}
		}
	}else{
		for(size_t i=0;i<=domain->pages-pages;i++)if(free_range(domain,i,pages)){
			first=i;
			break;
		}
	}
	if(first==SIZE_MAX)return EFI_OUT_OF_RESOURCES;
	physical=base+first*PAGE_SIZE;
	r=mm_map_pinned(domain->mm,physical,domain->memory,first*PAGE_SIZE,pages*PAGE_SIZE,prot);
	if(r)return EFI_OUT_OF_RESOURCES;
	memset((uint8_t*)mm_pinned_data(domain->memory)+first*PAGE_SIZE,0,pages*PAGE_SIZE);
	efi_inventory_lock();
	for(size_t i=0;i<pages;i++)domain->records[first+i]=(efi_page_record){
		.source=source,
		.type=type,
		.prot=prot,
		.first=first,
		.length=pages,
	};
	efi_inventory_unlock();
	domain->free_pages-=pages;
	domain->memory_generation++;
	*address=physical;
	return EFI_SUCCESS;
}

efi_status efi_domain_allocate_pages(efi_domain*domain,efi_allocate_type allocation,efi_memory_type type,size_t pages,uintn_t*address){
	efi_status status;
	if(!domain||!address)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	status=efi_allocate_locked(domain,allocation,type,pages,EFI_ALLOCATION_PAGES,efi_allocation_prot(type),address);
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_allocate_owned(efi_domain*domain,efi_memory_type type,size_t pages,uint32_t prot,uintn_t*address){
	efi_status status;
	if(!domain||!address)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	status=efi_allocate_locked(domain,allocate_any_pages,type,pages,EFI_ALLOCATION_OWNED,prot,address);
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_allocate_image(efi_domain*domain,efi_memory_type type,size_t pages,uintn_t*address){
	if(!domain||!address)return EFI_INVALID_PARAMETER;
	if(type!=efi_loader_code&&type!=efi_bs_code&&type!=efi_rs_code)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	efi_status status=efi_allocate_locked(domain,allocate_any_pages,type,pages,EFI_ALLOCATION_IMAGE,efi_allocation_prot(type),address);
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_allocate_pool(efi_domain*domain,efi_memory_type type,size_t size,uintn_t*address){
	efi_status status;
	size_t pages;
	if(!domain||!address)return EFI_INVALID_PARAMETER;
	if(size>SIZE_MAX-(PAGE_SIZE-1))return EFI_OUT_OF_RESOURCES;
	pages=(MAX(size,1)+PAGE_SIZE-1)/PAGE_SIZE;
	mutex_lock_uninterruptible(&domain->lock);
	status=efi_allocate_locked(domain,allocate_any_pages,type,pages,EFI_ALLOCATION_POOL,efi_allocation_prot(type),address);
	mutex_unlock(&domain->lock);
	return status;
}

static efi_status release_locked(efi_domain*domain,uintn_t address,size_t pages,efi_allocation_source source){
	uintn_t base=mm_pinned_phys(domain->memory);
	size_t first;
	int r;
	if(domain->state!=EFI_DOMAIN_LIVE)return EFI_ABORTED;
	if(!pages||address%PAGE_SIZE)return EFI_INVALID_PARAMETER;
	if(address<base)return EFI_NOT_FOUND;
	first=(address-base)/PAGE_SIZE;
	if(first>=domain->pages||pages>domain->pages-first)return EFI_NOT_FOUND;
	efi_allocation_source actual=domain->records[first].source;
	if(actual!=source&&!(source==EFI_ALLOCATION_OWNED&&actual==EFI_ALLOCATION_IMAGE))return EFI_NOT_FOUND;
	for(size_t i=0;i<pages;i++)if(domain->records[first+i].source!=actual)return EFI_NOT_FOUND;
	if(source!=EFI_ALLOCATION_PAGES){
		efi_page_record*record=&domain->records[first];
		if(record->first!=first||record->length!=pages)return EFI_NOT_FOUND;
	}
	/* Prepare splitting and validate every VMA before removing any mapping. */
	if((r=mm_unmap_pinned(domain->mm,address,pages*PAGE_SIZE)))return EFI_OUT_OF_RESOURCES;
	efi_inventory_lock();
	memset(domain->records+first,0,pages*sizeof(*domain->records));
	efi_inventory_unlock();
	memset((uint8_t*)mm_pinned_data(domain->memory)+first*PAGE_SIZE,0,pages*PAGE_SIZE);
	domain->free_pages+=pages;
	domain->memory_generation++;
	return EFI_SUCCESS;
}

efi_status efi_domain_free_pages(efi_domain*domain,uintn_t address,size_t pages){
	efi_status status;
	if(!domain)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	status=release_locked(domain,address,pages,EFI_ALLOCATION_PAGES);
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_free_owned(efi_domain*domain,uintn_t address,size_t pages){
	efi_status status;
	if(!domain)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	status=release_locked(domain,address,pages,EFI_ALLOCATION_OWNED);
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_free_pool(efi_domain*domain,uintn_t address){
	efi_status status=EFI_INVALID_PARAMETER;
	uintn_t base;
	size_t first;
	if(!domain)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	base=mm_pinned_phys(domain->memory);
	if(domain->state!=EFI_DOMAIN_LIVE){
		status=EFI_ABORTED;
		goto done;
	}
	if(address<base||address%PAGE_SIZE)goto done;
	first=(address-base)/PAGE_SIZE;
	if(first>=domain->pages||domain->records[first].source!=EFI_ALLOCATION_POOL||domain->records[first].first!=first)goto done;
	status=release_locked(domain,address,domain->records[first].length,EFI_ALLOCATION_POOL);
done:
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_pool_extent(efi_domain*domain,uintn_t address,size_t*size){
	if(!domain||!size)return EFI_INVALID_PARAMETER;
	efi_status status=EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	uintn_t base=mm_pinned_phys(domain->memory);
	if(domain->state!=EFI_DOMAIN_LIVE)status=EFI_ABORTED;
	else if(address>=base&&!(address%PAGE_SIZE)){
		size_t first=(address-base)/PAGE_SIZE;
		if(first<domain->pages){
			efi_page_record*record=&domain->records[first];
			if(record->source==EFI_ALLOCATION_POOL&&record->first==first&&record->length&&record->length<=domain->pages-first){
				*size=record->length*PAGE_SIZE;
				status=EFI_SUCCESS;
			}
		}
	}
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_consume_pool(efi_domain*domain,uintn_t address,void*buffer,size_t size){
	if(!domain||(!buffer&&size))return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	efi_status status=EFI_INVALID_PARAMETER;
	uintn_t base=mm_pinned_phys(domain->memory);
	if(domain->state!=EFI_DOMAIN_LIVE){
		status=EFI_ABORTED;
		goto done;
	}
	if(address<base||address%PAGE_SIZE)goto done;
	size_t first=(address-base)/PAGE_SIZE;
	if(first>=domain->pages)goto done;
	efi_page_record*record=&domain->records[first];
	if(record->source!=EFI_ALLOCATION_POOL||record->first!=first||!record->length||record->length>domain->pages-first)goto done;
	if(size>record->length*PAGE_SIZE)goto done;
	if(size&&mm_copy_from_user(domain->mm,buffer,address,size))goto done;
	status=release_locked(domain,address,record->length,EFI_ALLOCATION_POOL);
done:
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_protect_owned(efi_domain*domain,uintn_t address,size_t pages,efi_memory_type type,uint32_t prot){
	efi_status status=EFI_SUCCESS;
	uintn_t base;
	size_t first;
	if(!domain||!pages||address%PAGE_SIZE||!efi_allocation_type_valid(type)||(prot&~(VM_READ|VM_WRITE|VM_EXEC)))return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	base=mm_pinned_phys(domain->memory);
	if(domain->state!=EFI_DOMAIN_LIVE){
		status=EFI_ABORTED;
		goto done;
	}
	if(address<base||(first=(address-base)/PAGE_SIZE)>=domain->pages||pages>domain->pages-first){
		status=EFI_NOT_FOUND;
		goto done;
	}
	for(size_t i=0;i<pages;i++){
		efi_page_record*record=&domain->records[first+i];
		if(record->source!=EFI_ALLOCATION_OWNED&&record->source!=EFI_ALLOCATION_IMAGE){
			status=EFI_NOT_FOUND;
			goto done;
		}
		if(record->source==EFI_ALLOCATION_IMAGE&&record->type!=type){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
	}
	for(size_t i=0;i<pages;i++){
		if(mm_protect_area(domain->mm,address+i*PAGE_SIZE,PAGE_SIZE,prot)){
			status=EFI_OUT_OF_RESOURCES;
			break;
		}
		efi_inventory_lock();
		domain->records[first+i].type=type;
		domain->records[first+i].prot=prot;
		efi_inventory_unlock();
		domain->memory_generation++;
	}
done:
	mutex_unlock(&domain->lock);
	return status;
}
