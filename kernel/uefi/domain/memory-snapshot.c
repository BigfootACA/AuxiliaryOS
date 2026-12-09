/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"domain-private.h"
#include"memory-arena.h"
#include"memory-region.h"

static void page_description(const efi_page_record*record,efi_memory_type*type,uint64_t*attributes,bool allocation_map){
	*attributes=EFI_RAM_CACHE_CAPABILITIES;
	*type=record->source==EFI_ALLOCATION_FREE?efi_conventional_memory:record->type;
	if(record->source==EFI_ALLOCATION_FREE)return;
	uint32_t prot=allocation_map&&record->source==EFI_ALLOCATION_IMAGE?efi_allocation_prot(record->type):record->prot;
	if(!(prot&VM_EXEC))*attributes|=EFI_MEMORY_XP;
	if(!(prot&VM_WRITE))*attributes|=EFI_MEMORY_RO;
	if(!(prot&VM_READ))*attributes|=EFI_MEMORY_RP;
	if(*type==efi_rs_code||*type==efi_rs_data)*attributes|=EFI_MEMORY_RUNTIME;
}

static void snapshot_arena(const efi_arena_view*view,efi_memory_descriptor*map,size_t capacity,size_t*required,bool allocation_map,bool runtime){
	for(size_t first=0;first<view->pages;){
		size_t end=first+1;
		efi_memory_type type,next_type;
		uint64_t attributes,next_attributes;
		page_description(efi_arena_record(view,first),&type,&attributes,allocation_map);
		while(end<view->pages){
			page_description(efi_arena_record(view,end),&next_type,&next_attributes,allocation_map);
			if(type!=next_type||attributes!=next_attributes)break;
			end++;
		}
		if(runtime&&!(attributes&EFI_MEMORY_RUNTIME)){
			first=end;
			continue;
		}
		if(map&&*required<capacity){
			map[*required]=(efi_memory_descriptor){
				.type=type,
				.physical_start.uintn=mm_pinned_phys(view->memory)+first*PAGE_SIZE,
				.pages=end-first,
				.attribute=attributes,
			};
		}
		(*required)++;
		first=end;
	}
}

static efi_status snapshot_locked(efi_domain*domain,efi_memory_descriptor*map,size_t*count,uint64_t*generation,bool allocation_map,bool runtime){
	size_t required=0,capacity;
	efi_status status=EFI_SUCCESS;
	if(!domain||!count)return EFI_INVALID_PARAMETER;
	capacity=*count;
	if(domain->state!=EFI_DOMAIN_LIVE){
		status=EFI_ABORTED;
		goto done;
	}
	efi_arena_view primary,view;
	efi_arena_primary(domain,&primary);
	uintn_t base=mm_pinned_phys(primary.memory);
	bool emitted=false;
	for(list*l=list_first(domain->arenas);l;l=list_next(l)){
		efi_arena_extra(domain,container_of(l,efi_memory_arena,node),&view);
		if(!emitted&&mm_pinned_phys(view.memory)>base){
			snapshot_arena(&primary,map,capacity,&required,allocation_map,runtime);
			emitted=true;
		}
		snapshot_arena(&view,map,capacity,&required,allocation_map,runtime);
	}
	if(!emitted)snapshot_arena(&primary,map,capacity,&required,allocation_map,runtime);
	for(list*node=list_first(domain->regions);node;node=list_next(node)){
		container_val(region,node,efi_memory_region,node);
		efi_page_record record={.source=EFI_ALLOCATION_OWNED,.type=region->type,.prot=region->prot};
		efi_memory_type type;
		uint64_t attributes;
		page_description(&record,&type,&attributes,false);
		if(runtime&&!(attributes&EFI_MEMORY_RUNTIME))continue;
		if(map&&required<capacity)map[required]=(efi_memory_descriptor){
			.type=type,.physical_start.uintn=mm_pinned_phys(region->memory),
			.pages=mm_pinned_size(region->memory)/PAGE_SIZE,.attribute=attributes,
		};
		required++;
	}
	if(map&&required<=capacity)for(size_t index=1;index<required;index++){
		efi_memory_descriptor value=map[index];
		size_t position=index;
		while(position&&map[position-1].physical_start.uintn>value.physical_start.uintn){
			map[position]=map[position-1];
			position--;
		}
		map[position]=value;
	}
	*count=required;
	if(generation)*generation=domain->memory_generation;
	if(!map||capacity<required)status=EFI_BUFFER_TOO_SMALL;
done:
	return status;
}

efi_status efi_domain_memory_snapshot(efi_domain*domain,efi_memory_descriptor*map,size_t*count,uint64_t*generation){
	if(!domain)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	efi_status status=snapshot_locked(domain,map,count,generation,false,false);
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_runtime_memory_snapshot_locked(
	efi_domain*domain,efi_memory_descriptor*map,size_t*count,uint64_t*generation
){
	return snapshot_locked(domain,map,count,generation,false,true);
}

efi_status efi_domain_guest_map_locked(efi_domain*domain,efi_memory_descriptor*map,size_t*count,uint64_t*generation){
	return snapshot_locked(domain,map,count,generation,true,false);
}
