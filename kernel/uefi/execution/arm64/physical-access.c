/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"cpu-state-private.h"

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
	for(list*l=list_first(state->domain->mm->areas);l&&cursor<end;l=list_next(l)){
		container_val(area,l,vm_area,node);
		if(area->end<=cursor)continue;
		if(area->start>cursor||!(area->flags&VM_PINNED)||!area->pinned||(area->prot&wanted)!=wanted)break;
		uintn_t physical=mm_pinned_phys(area->pinned)+area->offset+cursor-area->start;
		if(physical!=cursor)break;
		cursor=MIN(end,area->end);
	}
	if(cursor==end)error=0;
	spinlock_unlock(&state->domain->mm->lock);
	return error;
}

static int read_physical(void*context,uint64_t address,void*data,size_t size){
	efi_arm64_cpu_state*state=context;
	if(authorize(context,address,size,ARM64_STAGE1_READ))return EFAULT;
	return mm_copy_from_user(state->domain->mm,data,(uintn_t)address,size);
}

const arm64_stage1_physical_ops efi_arm64_physical_ops={
	.read=read_physical,
	.authorize=authorize,
};
