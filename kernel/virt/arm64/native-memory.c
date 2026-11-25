/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Root replacement is a transaction across every vCPU of an owned VM. */

#include"native-objects.h"
#include"../../arch/arm64/cpu/hyp-vcpu.h"
#include<errno.h>

static int rearm_memory_locked(arm64_native_vm*vm){
	int result;
	if(vm->active)result=EBUSY;
	else if(!(result=arm64_stage2_restore(vm->stage2))){
		result=arm64_native_flush_vmid(vm->vmid);
		if(result){
			arm64_stage2_revoke(vm->stage2);
			vm->revoked=true;
		}else{
			vm->revoked=false;
			for(unsigned id=0;id<ARM64_NATIVE_MAX_VCPUS;id++)if(vm->vcpus[id]){
				__atomic_store_n(&vm->vcpus[id]->cache_ready,false,__ATOMIC_RELEASE);
				vm->vcpus[id]->memory_entry_ready=false;
				__atomic_store_n(&vm->vcpus[id]->setway_flushed,false,__ATOMIC_RELAXED);
			}
		}
	}
	return result;
}

int arm64_native_vm_replace_memory(arm64_native_vm*vm,virt_memory_view*memory){
	if(!vm||!memory)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	uint64_t epoch=vm->invalidate_epoch;
	if(vm->memory==memory){
		int result=rearm_memory_locked(vm);
		spinlock_unlock_irqrestore(&vm->lock,flags);
		return result;
	}
	spinlock_unlock_irqrestore(&vm->lock,flags);
	arm64_stage2*next=arm64_stage2_create(memory);
	if(!next)return errno?:ENOMEM;
	virt_memory_view*next_view=virt_memory_view_ref(memory),*old_view=NULL;
	arm64_stage2*old=NULL;
	int result=0;
	flags=spinlock_lock_irqsave(&vm->lock);
	if(vm->active)result=EBUSY;
	else if(epoch!=vm->invalidate_epoch||!virt_memory_view_valid(memory))result=EAGAIN;
	else if(virt_memory_view_ipa_bits(memory)!=virt_memory_view_ipa_bits(vm->memory))result=EINVAL;
	else if((result=arm64_native_flush_vmid(vm->vmid))==0){
		old=vm->stage2;
		old_view=vm->memory;
		vm->stage2=next;
		vm->memory=next_view;
		vm->revoked=false;
		for(unsigned id=0;id<ARM64_NATIVE_MAX_VCPUS;id++)if(vm->vcpus[id]){
			__atomic_store_n(&vm->vcpus[id]->cache_ready,false,__ATOMIC_RELEASE);
			vm->vcpus[id]->memory_entry_ready=false;
			__atomic_store_n(&vm->vcpus[id]->setway_flushed,false,__ATOMIC_RELAXED);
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

int arm64_native_vm_invalidate(arm64_native_vm*vm){
	if(!vm)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	vm->invalidate_epoch++;
	int result=0;
	if(!vm->revoked){
		arm64_stage2_revoke(vm->stage2);
		result=arm64_native_flush_vmid(vm->vmid);
		if(!result)vm->revoked=true;
	}
	spinlock_unlock_irqrestore(&vm->lock,flags);
	return result;
}
