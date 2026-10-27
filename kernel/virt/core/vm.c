/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"vm-objects.h"
#include<errno.h>
#include<stdlib.h>

virt_vm*virt_vm_create(virt_engine_kind kind,unsigned ipa_bits){
	virt_engine_info info;
	const virt_engine*engine=virt_engine_select(kind,ipa_bits,&info);
	if(!engine)return NULL;
	virt_memory*memory=virt_memory_create(ipa_bits);
	if(!memory)return NULL;
	virt_vm*vm=zalloc(sizeof(*vm));
	if(!vm){
		virt_memory_unref(memory);
		return NULL;
	}
	vm->refs=1;
	vm->engine=engine;
	vm->info=info;
	vm->memory=virt_memory_acquire(memory);
	virt_memory_unref(memory);
	mutex_init(&vm->control,"virt-vm-control");
	spinlock_init(&vm->lock);
	vm->quiescent=wait_queue_initiator("virt-vm-quiescent");
	int result=engine->ops->create_vm(vm->memory,&vm->backend);
	if(result){
		virt_memory_view_unref(vm->memory);
		free(vm);
		EPRET(result);
	}
	return vm;
}

virt_vm*virt_vm_ref(virt_vm*vm){
	if(vm)__atomic_add_fetch(&vm->refs,1,__ATOMIC_RELAXED);
	return vm;
}

void virt_vm_unref(virt_vm*vm){
	if(!vm||__atomic_sub_fetch(&vm->refs,1,__ATOMIC_ACQ_REL))return;
	vm->engine->ops->destroy_vm(vm->backend);
	virt_memory_view_unref(vm->memory);
	free(vm);
}

int virt_vm_get_info(const virt_vm*vm,virt_engine_info*info){
	if(!vm||!info)return EINVAL;
	*info=vm->info;
	return 0;
}

virt_memory_view*virt_vm_memory(virt_vm*vm){
	if(!vm)return NULL;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	virt_memory_view*view=virt_memory_view_ref(vm->memory);
	spinlock_unlock_irqrestore(&vm->lock,flags);
	return view;
}

/* vm->control serializes publication; source invalidation never takes it. */
int virt_vm_install_memory_locked(virt_vm*vm,virt_memory_view*next){
	if(!(vm->info.features&VIRT_ENGINE_REPLACE_MEMORY))return ENOTSUP;
	virt_memory_view*old=vm->memory;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	int result=0;
	uint64_t epoch=vm->invalidate_epoch;
	if(vm->stopped)result=ESHUTDOWN;
	else if(vm->invalidating||!virt_memory_view_valid(next))result=EAGAIN;
	if(result){
		spinlock_unlock_irqrestore(&vm->lock,flags);
		return result;
	}
	vm->updating=true;
	while(vm->active){
		result=wait_queue_wait_guarded_irqsave(&vm->quiescent,&vm->lock,&flags);
		if(result)break;
	}
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(!result)result=vm->engine->ops->replace_memory(vm->backend,next);
	flags=spinlock_lock_irqsave(&vm->lock);
	if(!result){
		vm->memory=virt_memory_view_ref(next);
		vm->revoked=vm->invalidating||epoch!=vm->invalidate_epoch||!virt_memory_view_valid(next);
	}
	vm->updating=false;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(!result)virt_memory_view_unref(old);
	return result;
}

int virt_vm_update_slot(virt_vm*vm,unsigned id,const virt_memory_slot*slot){
	if(!vm)return EINVAL;
	int result=mutex_lock(&vm->control);
	if(result)return result;
	if(vm->owned_size){mutex_unlock(&vm->control);return EBUSY;}
	virt_memory_view*next=virt_memory_view_replace(vm->memory,id,slot);
	if(!next)result=errno?:ENOMEM;
	else result=virt_vm_install_memory_locked(vm,next);
	virt_memory_view_unref(next);
	mutex_unlock(&vm->control);
	return result;
}

int virt_vm_replace_memory(virt_vm*vm,virt_memory_view*expected,virt_memory_view*next){
	if(!vm||!expected||!next||virt_memory_view_ipa_bits(expected)!=virt_memory_view_ipa_bits(next))return EINVAL;
	if(virt_memory_view_generation(next)<=virt_memory_view_generation(expected))return EINVAL;
	int result=mutex_lock(&vm->control);
	if(result)return result;
	if(vm->owned_size)result=EBUSY;
	else if(vm->memory!=expected)result=EAGAIN;
	else result=virt_vm_install_memory_locked(vm,next);
	mutex_unlock(&vm->control);
	return result;
}

int virt_vm_rearm_memory(virt_vm*vm,virt_memory_view*expected){
	if(!vm||!expected)return EINVAL;
	int result=mutex_lock(&vm->control);
	if(result)return result;
	if(vm->owned_size)result=EBUSY;
	else if(vm->memory!=expected)result=EAGAIN;
	else result=virt_vm_install_memory_locked(vm,expected);
	mutex_unlock(&vm->control);
	return result;
}

int virt_vm_invalidate_start(virt_vm*vm){
	if(!vm)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	vm->invalidating++;
	vm->invalidate_epoch++;
	vm->revoked=true;
	int result=ENOTSUP;
	if(vm->engine->ops->invalidate_memory)result=vm->engine->ops->invalidate_memory(vm->backend);
	if(result){
		vm->engine_error=result;
		vm->stopped=true;
		for(virt_vcpu*vcpu=vm->vcpus;vcpu;vcpu=vcpu->next)virt_vcpu_stop(vcpu);
	}
	spinlock_unlock_irqrestore(&vm->lock,flags);
	return result;
}

void virt_vm_invalidate_end(virt_vm*vm){
	if(!vm)return;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	if(vm->invalidating)vm->invalidating--;
	spinlock_unlock_irqrestore(&vm->lock,flags);
}

bool virt_vm_memory_revoked(virt_vm*vm){
	if(!vm)return true;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	bool revoked=vm->revoked||vm->invalidating;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	return revoked;
}

int virt_vm_stop(virt_vm*vm){
	if(!vm)return EINVAL;
	int result=mutex_lock(&vm->control);
	if(result)return result;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	vm->stopped=true;
	for(virt_vcpu*vcpu=vm->vcpus;vcpu;vcpu=vcpu->next)virt_vcpu_stop(vcpu);
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(vm->engine->ops->halt_vm)result=vm->engine->ops->halt_vm(vm->backend);
	if(result){
		mutex_unlock(&vm->control);
		return result;
	}
	flags=spinlock_lock_irqsave(&vm->lock);
	/* Closing a memory source must finish active accesses before removing
	 * its MM subscription. No source-MM lock is held at this boundary. */
	while(vm->active){
		if(wait_queue_wait_guarded_irqsave(&vm->quiescent,&vm->lock,&flags)){
			spinlock_unlock_irqrestore(&vm->lock,flags);
			task_yield();
			flags=spinlock_lock_irqsave(&vm->lock);
		}
	}
	spinlock_unlock_irqrestore(&vm->lock,flags);
	mutex_unlock(&vm->control);
	return 0;
}
