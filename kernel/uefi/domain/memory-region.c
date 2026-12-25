/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"domain-private.h"
#include"memory-region.h"
#include"memory-views.h"
#include"private.h"
#include<kernel/mm/page.h>
#include<kernel/mm/pinned-range.h>
#include<kernel/mm/page-range.h>

efi_status efi_domain_adopt_region(efi_domain*domain,mm_pinned_region*memory,efi_memory_type type,uint32_t prot,efi_memory_region**out){
	if(!domain||!out||!memory||!efi_allocation_type_valid(type)||(prot&~(VM_READ|VM_WRITE|VM_EXEC)))return EFI_INVALID_PARAMETER;
	*out=NULL;
	if(memory==domain->memory)return EFI_INVALID_PARAMETER;
	efi_memory_region*region=zalloc(sizeof(*region));
	if(!region)return EFI_OUT_OF_RESOURCES;
	region->memory=mm_pinned_ref(memory);
	region->type=type;
	region->prot=prot;
	mutex_lock_uninterruptible(&domain->lock);
	efi_status status=EFI_ABORTED;
	if(domain->state==EFI_DOMAIN_LIVE){
		int r=efi_private_charge(domain,region->memory);
		if(!r&&(r=efi_domain_map_views(domain,region->memory,prot,prot)))efi_private_uncharge(domain,region->memory);
		status=r?EFI_OUT_OF_RESOURCES:EFI_SUCCESS;
		if(!r){
			efi_inventory_lock();
			list_obj_add(&domain->regions,&region->node);
			efi_inventory_unlock();
			efi_domain_memory_changed_locked(domain,EFI_MEMORY_MAPPING_ADDED);
			*out=region;
		}
	}
	mutex_unlock(&domain->lock);
	if(status!=EFI_SUCCESS){
		mm_pinned_unref(region->memory);
		free(region);
	}
	return status;
}

efi_status efi_domain_allocate_region(efi_domain*domain,efi_memory_type type,size_t size,uint32_t prot,efi_memory_region**out){
	if(!domain||!out||!size||!efi_allocation_type_valid(type)||(prot&~(VM_READ|VM_WRITE|VM_EXEC)))return EFI_INVALID_PARAMETER;
	*out=NULL;
	mm_pinned_region*memory=NULL;
	if(size<=((size_t)PAGE_SIZE<<(MAX_ORDER-1))){
		unsigned order=0;
		while(size>((size_t)PAGE_SIZE<<order))order++;
		memory=mm_pinned_alloc(order);
	}else{
		if(size>SIZE_MAX-(PAGE_SIZE-1))return EFI_INVALID_PARAMETER;
		mm_page_range_request request={
			.pages=round_up(size,PAGE_SIZE)/PAGE_SIZE,
			.minimum=VIRT_USER_START,
			.maximum=VIRT_USER_END-1,
			.alignment_pages=1,
			.policy=MM_PAGE_RANGE_FIRST,
		};
		memory=mm_pinned_alloc_range(&request);
	}
	if(!memory)return EFI_OUT_OF_RESOURCES;
	efi_status status=efi_domain_adopt_region(domain,memory,type,prot,out);
	mm_pinned_unref(memory);
	return status;
}

efi_status efi_domain_allocate_region_below(
	efi_domain*domain,efi_memory_type type,size_t size,uint32_t prot,uint64_t limit,efi_memory_region**out
){
	if(!domain||!out||!size||size>SIZE_MAX-(PAGE_SIZE-1)||!efi_allocation_type_valid(type))return EFI_INVALID_PARAMETER;
	*out=NULL;
	mm_page_range_request request={
		.pages=round_up(size,PAGE_SIZE)/PAGE_SIZE,
		.minimum=VIRT_USER_START,
		.maximum=MIN((uint64_t)VIRT_USER_END-1,limit),
		.alignment_pages=1,
		.policy=MM_PAGE_RANGE_LAST,
	};
	mm_pinned_region*memory=mm_pinned_alloc_range(&request);
	if(!memory)return EFI_OUT_OF_RESOURCES;
	efi_status status=efi_domain_adopt_region(domain,memory,type,prot,out);
	mm_pinned_unref(memory);
	return status;
}

efi_status efi_domain_release_region(efi_domain*domain,efi_memory_region*region){
	if(!domain||!region)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	bool found=false;
	for(list*l=list_first(domain->regions);l;l=list_next(l))if(l==&region->node)found=true;
	efi_status status=EFI_NOT_FOUND;
	if(found){
		int r=efi_domain_unmap_views(domain,region->memory);
		status=r?EFI_OUT_OF_RESOURCES:EFI_SUCCESS;
		if(!r){
			efi_inventory_lock();
			list_obj_strip(&domain->regions,&region->node);
			efi_inventory_unlock();
			efi_domain_memory_changed_locked(domain,EFI_MEMORY_MAPPING_REVOKED);
			efi_private_uncharge(domain,region->memory);
		}
	}
	mutex_unlock(&domain->lock);
	if(status==EFI_SUCCESS){
		mm_pinned_unref(region->memory);
		free(region);
	}
	return status;
}

void efi_regions_clear(efi_domain*domain){
	while(domain->regions){
		container_val(region,list_first(domain->regions),efi_memory_region,node);
		if(efi_domain_release_region(domain,region)!=EFI_SUCCESS)break;
	}
}
