/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"cpu-state-private.h"

int efi_arm64_table_grow(efi_arm64_cpu_state*state){
	if(state->sealed)return EAGAIN;
	efi_arm64_table_chunk*chunk=zalloc(sizeof(*chunk));
	if(!chunk)return ENOMEM;
	efi_status status=efi_domain_allocate_region(
		state->domain,efi_bs_data,EFI_ARM64_TABLE_CHUNK_PAGES*PAGE_SIZE,
		VM_READ,&chunk->region
	);
	if(status!=EFI_SUCCESS){
		free(chunk);
		return status==EFI_ABORTED?ECANCELED:ENOMEM;
	}
	list_obj_add(&state->chunks,&chunk->node);
	return 0;
}

static uint64_t*table_pointer(efi_arm64_cpu_state*state,uint64_t address){
	for(list*l=list_first(state->chunks);l;l=list_next(l)){
		container_val(chunk,l,efi_arm64_table_chunk,node);
		uint64_t start=mm_pinned_phys(chunk->region->memory);
		if(address>=start&&address-start<(uint64_t)chunk->used*PAGE_SIZE&&!(address&(PAGE_SIZE-1)))
			return (void*)((uint8_t*)mm_pinned_data(chunk->region->memory)+address-start);
	}
	return NULL;
}

int efi_arm64_table_read_locked(void*context,uint64_t address,void*data,size_t size){
	efi_arm64_cpu_state*state=context;
	if(!state||!data||!size)return EFAULT;
	if(size==sizeof(uint64_t)&&!(address&(sizeof(uint64_t)-1))){
		for(list*l=list_first(state->chunks);l;l=list_next(l)){
			container_val(chunk,l,efi_arm64_table_chunk,node);
			if(chunk->region->prot!=VM_READ)continue;
			uint64_t start=mm_pinned_phys(chunk->region->memory);
			uint64_t used=(uint64_t)chunk->used*PAGE_SIZE;
			if(address<start||address-start>=used||size>used-(address-start))continue;
			/* This is retained private backing, published read-only and never
			 * owned by AllocatePages/Pool. The attachment locks serialize its
			 * refresh and release. Read the actual descriptor on every walk. */
			uint64_t*source=(void*)((uint8_t*)mm_pinned_data(chunk->region->memory)+address-start);
			uint64_t descriptor=__atomic_load_n(source,__ATOMIC_ACQUIRE);
			memcpy(data,&descriptor,sizeof(descriptor));
			return 0;
		}
	}
	return efi_arm64_physical_ops.read_authorized(context,address,data,size);
}

static uint64_t allocate_table(efi_arm64_cpu_state*state){
	for(list*l=list_first(state->chunks);l;l=list_next(l)){
		container_val(chunk,l,efi_arm64_table_chunk,node);
		if(chunk->used<EFI_ARM64_TABLE_CHUNK_PAGES){
			uint64_t address=mm_pinned_phys(chunk->region->memory)+(uint64_t)chunk->used++*PAGE_SIZE;
			memzero(table_pointer(state,address),PAGE_SIZE);
			return address;
		}
	}
	return 0;
}

static uint64_t leaf_value(const vm_area*area,uint64_t address){
	if(!area||!(area->flags&VM_PINNED)||!area->pinned||!(area->prot&VM_READ))return 0;
	uint64_t physical=mm_pinned_phys(area->pinned)+area->offset+address-area->start;
	if(physical!=address)return 0;
	uint64_t value=physical|EFI_ARM64_TABLE_VALID|EFI_ARM64_TABLE_NEXT|EFI_ARM64_TABLE_AF|EFI_ARM64_TABLE_ATTR;
	if(!(area->prot&VM_WRITE))value|=EFI_ARM64_TABLE_RO;
	if(!(area->prot&VM_EXEC))value|=EFI_ARM64_TABLE_PXN|EFI_ARM64_TABLE_UXN;
	return value;
}

static int refresh_existing(efi_arm64_cpu_state*state,uint64_t physical,unsigned level,uint64_t prefix,list**cursor){
	uint64_t*table=table_pointer(state,physical);
	if(!table)return EFAULT;
	unsigned shift=EFI_ARM64_TABLE_PAGE_SHIFT+9U*(3U-level);
	for(unsigned index=0;index<EFI_ARM64_TABLE_ENTRIES;index++){
		uint64_t descriptor=__atomic_load_n(table+index,__ATOMIC_ACQUIRE);
		if(!(descriptor&EFI_ARM64_TABLE_VALID))continue;
		uint64_t address=prefix|((uint64_t)index<<shift);
		if(level<3){
			if(!(descriptor&EFI_ARM64_TABLE_NEXT))return EFAULT;
			int error=refresh_existing(state,descriptor&EFI_ARM64_TABLE_ADDRESS,level+1,address,cursor);
			if(error)return error;
			continue;
		}
		vm_area*area=NULL;
		while(*cursor){
			area=container_of(*cursor,vm_area,node);
			if(area->end>address)break;
			*cursor=list_next(*cursor);
		}
		if(!*cursor||!area||area->start>address)area=NULL;
		__atomic_store_n(table+index,leaf_value(area,address),__ATOMIC_RELEASE);
	}
	return 0;
}

static int insert_page(efi_arm64_cpu_state*state,const vm_area*area,uint64_t address){
	uint64_t physical=state->root;
	for(unsigned level=0;level<=3;level++){
		uint64_t*table=table_pointer(state,physical);
		if(!table)return EFAULT;
		unsigned shift=EFI_ARM64_TABLE_PAGE_SHIFT+9U*(3U-level);
		unsigned index=(unsigned)((address>>shift)&(EFI_ARM64_TABLE_ENTRIES-1));
		if(level==3){
			__atomic_store_n(table+index,leaf_value(area,address),__ATOMIC_RELEASE);
			return 0;
		}
		uint64_t descriptor=__atomic_load_n(table+index,__ATOMIC_ACQUIRE);
		if(!(descriptor&EFI_ARM64_TABLE_VALID)){
			uint64_t child=allocate_table(state);
			if(!child)return ENOSPC;
			mem_barrier();
			descriptor=child|EFI_ARM64_TABLE_VALID|EFI_ARM64_TABLE_NEXT;
			__atomic_store_n(table+index,descriptor,__ATOMIC_RELEASE);
		}
		physical=descriptor&EFI_ARM64_TABLE_ADDRESS;
	}
	return EFAULT;
}

int efi_arm64_table_refresh(efi_arm64_cpu_state*state){
	for(;;){
		if(!state->root){
			if(!state->chunks){
				int error=efi_arm64_table_grow(state);
				if(error)return error;
			}
			state->root=allocate_table(state);
			if(!state->root)return ENOMEM;
		}
		mutex_lock_uninterruptible(&state->domain->lock);
		if(state->domain->state!=EFI_DOMAIN_LIVE){
			mutex_unlock(&state->domain->lock);
			return ECANCELED;
		}
		uint64_t generation=state->domain->memory_generation;
		if(generation==state->mapping_generation){
			mutex_unlock(&state->domain->lock);
			return 0;
		}
		spinlock_lock(&state->domain->mm->lock);
		list*cursor=list_first(state->domain->mm->areas);
		int error=refresh_existing(state,state->root,0,0,&cursor);
		for(list*l=list_first(state->domain->mm->areas);!error&&l;l=list_next(l)){
			container_val(area,l,vm_area,node);
			if(!(area->flags&VM_PINNED)||!area->pinned||area->start!=mm_pinned_phys(area->pinned)+area->offset)continue;
			for(uintn_t address=area->start;!error&&address<area->end;address+=PAGE_SIZE)error=insert_page(state,area,address);
		}
		spinlock_unlock(&state->domain->mm->lock);
		if(!error){
			state->mapping_generation=generation;
			uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
			arm64_stage1_invalidate(&state->translation);
			spinlock_unlock_irqrestore(&state->translation_lock,flags);
			mem_barrier();
		}
		mutex_unlock(&state->domain->lock);
		if(error!=ENOSPC)return error;
		/* Allocate outside both the VMA spinlock and the domain mutex. Existing
		 * tables keep their addresses; a new chunk supplies only new children. */
		if((error=efi_arm64_table_grow(state)))return error;
	}
}
