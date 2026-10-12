/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include<platform.h>

bool efi_guest_address_valid(mm_struct*mm,uintn_t address){
	bool valid=false;
	if(!address||(address&3))return false;
	spinlock_lock(&mm->lock);
	for(list*l=list_first(mm->areas);l;l=list_next(l)){
		container_val(area,l,vm_area,node);
		if(area->start<=address&&address<area->end){
			valid=!!(area->prot&VM_EXEC);
			break;
		}
	}
	spinlock_unlock(&mm->lock);
	return valid;
}

void efi_guest_save(efi_execution*image,task*owner,cpu_context*context,efi_guest_frame*frame){
#if defined(HAVE_cpu_context_aarch64)
	frame->cpu=context->arm64;
	frame->stack_selector=image->arm64_cpu.registers[ARM64_EMULATED_SPSEL];
#else
	(void)context;
#endif
	frame->tpl=image->tpl;
	frame->tls=owner->user_tls;
	frame->previous=image->current;
	frame->continuation=image->continuation;
	memzero(&image->continuation,sizeof(image->continuation));
}

void efi_guest_restore(efi_execution*image,task*owner,cpu_context*context,efi_guest_frame*frame){
	free(image->continuation.handles);
#if defined(HAVE_cpu_context_aarch64)
	context->arm64=frame->cpu;
	image->arm64_cpu.registers[ARM64_EMULATED_SPSEL]=frame->stack_selector;
	arm_write_tpidr(frame->tls);
#else
	(void)context;
#endif
	image->continuation=frame->continuation;
	owner->user_tls=frame->tls;
	image->current=frame->previous;
	efi_execution_tpl(image,frame->tpl);
}
