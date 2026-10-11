/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"domain-private.h"

static void page_description(const efi_page_record*record,efi_memory_type*type,uint64_t*attributes){
	*attributes=EFI_MEMORY_WB;
	*type=record->source==EFI_ALLOCATION_FREE?efi_conventional_memory:record->type;
	if(record->source==EFI_ALLOCATION_FREE)return;
	uint32_t prot=record->source==EFI_ALLOCATION_IMAGE?efi_allocation_prot(record->type):record->prot;
	if(!(prot&VM_EXEC))*attributes|=EFI_MEMORY_XP;
	if(!(prot&VM_WRITE))*attributes|=EFI_MEMORY_RO;
	if(!(prot&VM_READ))*attributes|=EFI_MEMORY_RP;
	if(*type==efi_rs_code||*type==efi_rs_data)*attributes|=EFI_MEMORY_RUNTIME;
}

efi_status efi_domain_memory_snapshot(efi_domain*domain,efi_memory_descriptor*map,size_t*count,uint64_t*generation){
	size_t required=0,capacity;
	efi_status status=EFI_SUCCESS;
	if(!domain||!count||!generation)return EFI_INVALID_PARAMETER;
	capacity=*count;
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state!=EFI_DOMAIN_LIVE){
		status=EFI_ABORTED;
		goto done;
	}
	for(size_t first=0;first<domain->pages;){
		size_t end=first+1;
		efi_memory_type type,next_type;
		uint64_t attributes,next_attributes;
		page_description(&domain->records[first],&type,&attributes);
		while(end<domain->pages){
			page_description(&domain->records[end],&next_type,&next_attributes);
			if(type!=next_type||attributes!=next_attributes)break;
			end++;
		}
		if(map&&required<capacity){
			memset(&map[required],0,sizeof(map[required]));
			map[required].type=type;
			map[required].physical_start.uintn=mm_pinned_phys(domain->memory)+first*PAGE_SIZE;
			map[required].pages=end-first;
			map[required].attribute=attributes;
		}
		required++;
		first=end;
	}
	*count=required;
	*generation=domain->memory_generation;
	if(!map||capacity<required)status=EFI_BUFFER_TOO_SMALL;
done:
	mutex_unlock(&domain->lock);
	return status;
}
