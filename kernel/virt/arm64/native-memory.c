/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Root replacement is a transaction across every vCPU of an owned VM. */

#include"native-objects.h"
#include"../../arch/arm64/cpu/hyp-vcpu.h"
#include<errno.h>

int arm64_native_vm_replace_memory(arm64_native_vm*vm,virt_memory_view*memory){
	if(!vm||!memory)return EINVAL;
	arm64_stage2*next=arm64_stage2_create(memory);
	if(!next)return errno?:ENOMEM;
	virt_memory_view*next_view=virt_memory_view_ref(memory),*old_view=NULL;
	arm64_stage2*old=NULL;
	int result=0;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	if(vm->active)result=EBUSY;
	else if(virt_memory_view_ipa_bits(memory)!=virt_memory_view_ipa_bits(vm->memory))result=EINVAL;
	else if((result=arm64_native_flush_vmid(vm->vmid))==0){
		old=vm->stage2;
		old_view=vm->memory;
		vm->stage2=next;
		vm->memory=next_view;
		for(unsigned id=0;id<ARM64_NATIVE_MAX_VCPUS;id++)if(vm->vcpus[id]){
			native_vcpu_context*context=mm_pinned_data(vm->vcpus[id]->context);
			context->root=arm64_stage2_root(next);
			context->vtcr=arm64_stage2_control(next);
		}
		next=NULL;
		next_view=NULL;
	}
	spinlock_unlock_irqrestore(&vm->lock,flags);
	arm64_stage2_unref(old);
	virt_memory_view_unref(old_view);
	arm64_stage2_unref(next);
	virt_memory_view_unref(next_view);
	return result;
}
