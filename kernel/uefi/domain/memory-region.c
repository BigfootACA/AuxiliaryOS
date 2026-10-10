/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"domain-private.h"
#include"memory-region.h"
#include<kernel/mm/page.h>

efi_status efi_domain_allocate_region(efi_domain*domain,efi_memory_type type,size_t size,uint32_t prot,efi_memory_region**out){
	if(!domain||!out||!size||!efi_allocation_type_valid(type)||(prot&~(VM_READ|VM_WRITE|VM_EXEC)))return EFI_INVALID_PARAMETER;
	*out=NULL;
	unsigned order=0;
	while(order<MAX_ORDER&&size>((size_t)PAGE_SIZE<<order))order++;
	if(order>=MAX_ORDER)return EFI_OUT_OF_RESOURCES;
	efi_memory_region*region=zalloc(sizeof(*region));
	if(!region)return EFI_OUT_OF_RESOURCES;
	if(!(region->memory=mm_pinned_alloc(order))){
		free(region);
		return EFI_OUT_OF_RESOURCES;
	}
	region->type=type;
	region->prot=prot;
	mutex_lock_uninterruptible(&domain->lock);
	efi_status status=EFI_ABORTED;
	if(domain->state==EFI_DOMAIN_LIVE){
		int r=mm_map_pinned(domain->mm,mm_pinned_phys(region->memory),region->memory,0,mm_pinned_size(region->memory),prot);
		status=r?EFI_OUT_OF_RESOURCES:EFI_SUCCESS;
		if(!r){
			efi_inventory_lock();
			list_obj_add(&domain->regions,&region->node);
			efi_inventory_unlock();
			domain->memory_generation++;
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

efi_status efi_domain_release_region(efi_domain*domain,efi_memory_region*region){
	if(!domain||!region)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	bool found=false;
	for(list*l=list_first(domain->regions);l;l=list_next(l))if(l==&region->node)found=true;
	efi_status status=EFI_NOT_FOUND;
	if(found){
		int r=mm_unmap_pinned(domain->mm,mm_pinned_phys(region->memory),mm_pinned_size(region->memory));
		status=r?EFI_OUT_OF_RESOURCES:EFI_SUCCESS;
		if(!r){
			efi_inventory_lock();
			list_obj_strip(&domain->regions,&region->node);
			efi_inventory_unlock();
			domain->memory_generation++;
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
