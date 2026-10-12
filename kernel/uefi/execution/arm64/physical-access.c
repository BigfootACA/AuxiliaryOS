/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"cpu-state-private.h"
#include<kernel/mm/memory.h>

static vm_area*physical_area_locked(efi_arm64_cpu_state*state,uintn_t address,uint32_t wanted){
	for(list*l=list_first(state->domain->mm->areas);l;l=list_next(l)){
		container_val(area,l,vm_area,node);
		if(address<area->start||address>=area->end)continue;
		if(!(area->flags&VM_PINNED)||!area->pinned||(area->prot&wanted)!=wanted)return NULL;
		uintn_t physical=mm_pinned_phys(area->pinned)+area->offset+address-area->start;
		return physical==address?area:NULL;
	}
	return NULL;
}

static int authorize(void*context,uint64_t address,size_t size,arm64_stage1_access access){
	efi_arm64_cpu_state*state=context;
	if(!size||address>UINTN_MAX||size>UINTN_MAX-address)return EFAULT;
	uintn_t cursor=(uintn_t)address,end=cursor+size;
	uint32_t wanted=0;
	if(access&ARM64_STAGE1_READ)wanted|=VM_READ;
	if(access&ARM64_STAGE1_WRITE)wanted|=VM_WRITE;
	if(access&ARM64_STAGE1_EXECUTE)wanted|=VM_EXEC;
	int error=EFAULT;
	spinlock_lock(&state->domain->mm->lock);
	while(cursor<end){
		vm_area*area=physical_area_locked(state,cursor,wanted);
		if(!area)break;
		cursor=MIN(end,area->end);
	}
	if(cursor==end)error=0;
	spinlock_unlock(&state->domain->mm->lock);
	return error;
}

static int read_physical(void*context,uint64_t address,void*data,size_t size){
	efi_arm64_cpu_state*state=context;
	return efi_arm64_physical_copy(state,address,data,size,false);
}

#define EFI_PHYSICAL_SCALAR(_type) \
	if(size==sizeof(_type)&&!(address&(sizeof(_type)-1))){ \
		_type value; \
		if(write){ \
			memcpy(&value,buffer,sizeof(value)); \
			__atomic_store_n((_type*)physical,value,__ATOMIC_RELEASE); \
		}else{ \
			value=__atomic_load_n((_type*)physical,__ATOMIC_ACQUIRE); \
			memcpy(buffer,&value,sizeof(value)); \
		} \
		return true; \
	}

static bool copy_scalar(void*physical,void*buffer,uintn_t address,size_t size,bool write){
	EFI_PHYSICAL_SCALAR(uint8_t)
	EFI_PHYSICAL_SCALAR(uint16_t)
	EFI_PHYSICAL_SCALAR(uint32_t)
	EFI_PHYSICAL_SCALAR(uint64_t)
	return false;
}

#undef EFI_PHYSICAL_SCALAR

int efi_arm64_physical_copy(efi_arm64_cpu_state*state,uint64_t address,void*buffer,size_t size,bool write){
	if(!buffer||!size||address>UINTN_MAX||size>UINTN_MAX-address)return EFAULT;
	uint32_t wanted=write?VM_WRITE:VM_READ;
	/* Recheck and copy under the physical VMA lock. A service may already
	 * hold the domain mutex; readers neither acquire it nor recurse into
	 * the execution binding's virtual-address user-copy hook. */
	for(size_t done=0;done<size;){
		uintn_t cursor=(uintn_t)address+done;
		spinlock_lock(&state->domain->mm->lock);
		vm_area*area=physical_area_locked(state,cursor,wanted);
		if(!area){
			spinlock_unlock(&state->domain->mm->lock);
			return EFAULT;
		}
		size_t chunk=MIN(size-done,(size_t)(area->end-cursor));
		void*physical=(void*)mm_phys_to_virt(cursor);
		if(!copy_scalar(physical,(uint8_t*)buffer+done,cursor,chunk,write)){
			if(write)memcpy(physical,(uint8_t*)buffer+done,chunk);
			else memcpy((uint8_t*)buffer+done,physical,chunk);
		}
		spinlock_unlock(&state->domain->mm->lock);
		done+=chunk;
	}
	return 0;
}

mm_pinned_region*efi_arm64_physical_pin(efi_arm64_cpu_state*state,uintn_t address,size_t*offset,uint32_t*prot){
	mm_pinned_region*pin=NULL;
	spinlock_lock(&state->domain->mm->lock);
	for(list*l=list_first(state->domain->mm->areas);l;l=list_next(l)){
		container_val(area,l,vm_area,node);
		if(address<area->start||address>=area->end)continue;
		if(!(area->flags&VM_PINNED)||!area->pinned||PAGE_SIZE>area->end-address)break;
		size_t backing=area->offset+address-area->start;
		if(mm_pinned_phys(area->pinned)+backing!=address)break;
		pin=mm_pinned_ref(area->pinned);
		*offset=backing;
		*prot=area->prot;
		break;
	}
	spinlock_unlock(&state->domain->mm->lock);
	return pin;
}

const arm64_stage1_physical_ops efi_arm64_physical_ops={
	.read=read_physical,
	.authorize=authorize,
};
