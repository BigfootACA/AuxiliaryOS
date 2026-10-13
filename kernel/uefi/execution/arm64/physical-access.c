/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"cpu-state-private.h"
#include<kernel/mm/memory.h>
#include<arch/arm64/emulated-atomic.h>

static vm_area*physical_area_locked(efi_arm64_cpu_state*state,uintn_t address,uint32_t wanted){
	for(list*l=list_first(state->domain->mm->areas);l;l=list_next(l)){
		container_val(area,l,vm_area,node);
		if(address<area->start)return NULL;
		if(address>=area->end)continue;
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

static void copy_bytes(void*physical,void*buffer,uintn_t address,size_t size,bool write){
	if(copy_scalar(physical,buffer,address,size,write))return;
	if(write)memcpy(physical,buffer,size);
	else memcpy(buffer,physical,size);
}

static int copy_physical(
	efi_arm64_cpu_state*state,uint64_t address,void*buffer,size_t size,
	unsigned element_size,unsigned element_offset,bool write
){
	if(!state||!buffer||!size||address>UINTN_MAX||size>UINTN_MAX-address)return EFAULT;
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
		/* Resolve and authorize the span once, retaining the lock while its
		 * scalar lanes transfer. No VMA pointer survives a lock release. */
		if(element_size)for(size_t at=0;at<chunk;){
			size_t lane=MIN(chunk-at,element_size-(element_offset+done+at)%element_size);
			copy_bytes((uint8_t*)physical+at,(uint8_t*)buffer+done+at,cursor+at,lane,write);
			at+=lane;
		}else copy_bytes(physical,(uint8_t*)buffer+done,cursor,chunk,write);
		spinlock_unlock(&state->domain->mm->lock);
		done+=chunk;
	}
	return 0;
}

int efi_arm64_physical_copy(efi_arm64_cpu_state*state,uint64_t address,void*buffer,size_t size,bool write){
	return copy_physical(state,address,buffer,size,0,0,write);
}

int efi_arm64_physical_instruction(efi_arm64_cpu_state*state,uint64_t address,uint32_t*instruction){
	if(!state||!instruction||(address&3U)||address>UINTN_MAX-sizeof(*instruction))return EFAULT;
	int error=EFAULT;
	spinlock_lock(&state->domain->mm->lock);
	vm_area*area=physical_area_locked(state,address,VM_READ|VM_EXEC);
	if(area&&sizeof(*instruction)<=area->end-address){
		*instruction=__atomic_load_n((uint32_t*)mm_phys_to_virt(address),__ATOMIC_ACQUIRE);
		error=0;
	}
	spinlock_unlock(&state->domain->mm->lock);
	return error;
}

int efi_arm64_physical_compare_exchange(
	efi_arm64_cpu_state*state,uint64_t address,size_t size,void*expected,const void*desired,bool*exchanged
){
	if(!state||!expected||!desired||!exchanged||!size||(size&(size-1))||size>16)return EINVAL;
	if(address>UINTN_MAX||size>UINTN_MAX-address||(address&(size-1)))return EFAULT;
	int error=EFAULT;
	spinlock_lock(&state->domain->mm->lock);
	vm_area*area=physical_area_locked(state,(uintn_t)address,VM_READ|VM_WRITE);
	if(area&&size<=area->end-address){
		error=arm64_atomic_compare_exchange((void*)mm_phys_to_virt((uintn_t)address),size,expected,desired,exchanged);
	}
	spinlock_unlock(&state->domain->mm->lock);
	return error;
}

int efi_arm64_physical_elements(
	efi_arm64_cpu_state*state,uint64_t address,void*buffer,size_t size,
	unsigned element_size,unsigned element_offset,bool write
){
	if(!element_size||element_size>16||(element_size&(element_size-1))||element_offset>=element_size||size>64)return EINVAL;
	return copy_physical(state,address,buffer,size,element_size,element_offset,write);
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
	.read_authorized=read_physical,
};
