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

int virt_vm_update_slot(virt_vm*vm,unsigned id,const virt_memory_slot*slot){
	if(!vm)return EINVAL;
	int result=mutex_lock(&vm->control);
	if(result)return result;
	virt_memory_view*old=vm->memory,*next=NULL;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	if(vm->stopped)result=ESHUTDOWN;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(result)goto done;
	next=virt_memory_view_replace(old,id,slot);
	if(!next){
		result=errno?:ENOMEM;
		goto done;
	}
	flags=spinlock_lock_irqsave(&vm->lock);
	vm->updating=true;
	while(vm->active){
		result=wait_queue_wait_guarded_irqsave(&vm->quiescent,&vm->lock,&flags);
		if(result)break;
	}
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(!result)result=vm->engine->ops->replace_memory(vm->backend,next);
	flags=spinlock_lock_irqsave(&vm->lock);
	if(!result){
		vm->memory=next;
		next=NULL;
	}
	vm->updating=false;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(!result)virt_memory_view_unref(old);
done:
	virt_memory_view_unref(next);
	mutex_unlock(&vm->control);
	return result;
}

int virt_vm_stop(virt_vm*vm){
	if(!vm)return EINVAL;
	int result=mutex_lock(&vm->control);
	if(result)return result;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	vm->stopped=true;
	for(virt_vcpu*vcpu=vm->vcpus;vcpu;vcpu=vcpu->next)virt_vcpu_stop(vcpu);
	spinlock_unlock_irqrestore(&vm->lock,flags);
	mutex_unlock(&vm->control);
	return 0;
}
