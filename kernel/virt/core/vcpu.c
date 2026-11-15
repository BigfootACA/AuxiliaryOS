/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"vm-objects.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

virt_vcpu*virt_vcpu_ref(virt_vcpu*vcpu){
	if(vcpu)__atomic_add_fetch(&vcpu->refs,1,__ATOMIC_RELAXED);
	return vcpu;
}

void virt_vcpu_unref(virt_vcpu*vcpu){
	if(!vcpu||__atomic_sub_fetch(&vcpu->refs,1,__ATOMIC_ACQ_REL))return;
	virt_vm*vm=vcpu->vm;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	virt_vcpu**link=&vm->vcpus;
	while(*link&&*link!=vcpu)link=&(*link)->next;
	if(*link)*link=vcpu->next;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	vm->engine->ops->destroy_vcpu(vcpu->backend);
	free(vcpu);
	virt_vm_unref(vm);
}

virt_vm*virt_vcpu_vm(virt_vcpu*vcpu){
	return vcpu?vcpu->vm:NULL;
}

virt_vcpu*virt_vcpu_create(virt_vm*vm,unsigned id){
	if(!vm||id>=vm->info.max_vcpus)EPRET(EINVAL);
	int result=mutex_lock(&vm->control);
	if(result)EPRET(result);
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	if(vm->stopped)result=ESHUTDOWN;
	for(virt_vcpu*cpu=vm->vcpus;cpu;cpu=cpu->next)if(cpu->id==id)result=EEXIST;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	virt_vcpu*vcpu=NULL;
	if(result)goto done;
	if(!(vcpu=zalloc(sizeof(*vcpu)))){
		result=ENOMEM;
		goto done;
	}
	result=vm->engine->ops->create_vcpu(vm->backend,id,&vcpu->backend);
	if(result){
		free(vcpu);
		vcpu=NULL;
		goto done;
	}
	vcpu->refs=1;
	vcpu->id=id;
	vcpu->vm=virt_vm_ref(vm);
	flags=spinlock_lock_irqsave(&vm->lock);
	vcpu->next=vm->vcpus;
	vm->vcpus=vcpu;
	spinlock_unlock_irqrestore(&vm->lock,flags);
done:
	mutex_unlock(&vm->control);
	if(result)EPRET(result);
	return vcpu;
}

static bool take_cpu(virt_vcpu*vcpu){
	unsigned expected=0;
	return __atomic_compare_exchange_n(&vcpu->busy,&expected,1,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED);
}

int virt_vcpu_get_state(virt_vcpu*vcpu,void*state,size_t size){
	if(vcpu&&!(vcpu->vm->info.capabilities&VIRT_CAP_STATE))return ENOTSUP;
	if(!vcpu||!state||size!=vcpu->vm->info.state_size)return EINVAL;
	if(!take_cpu(vcpu))return EBUSY;
	int result=vcpu->vm->engine->ops->get_state(vcpu->backend,state);
	__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
	return result;
}

int virt_vcpu_set_state(virt_vcpu*vcpu,const void*state,size_t size){
	if(vcpu&&!(vcpu->vm->info.capabilities&VIRT_CAP_STATE))return ENOTSUP;
	if(!vcpu||!state||size!=vcpu->vm->info.state_size)return EINVAL;
	if(!take_cpu(vcpu))return EBUSY;
	uintn_t flags=spinlock_lock_irqsave(&vcpu->vm->lock);
	int result=vcpu->vm->stopped?ESHUTDOWN:0;
	spinlock_unlock_irqrestore(&vcpu->vm->lock,flags);
	if(!result)result=vcpu->vm->engine->ops->set_state(vcpu->backend,state);
	if(!result)__atomic_store_n(&vcpu->stopped,false,__ATOMIC_RELEASE);
	__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
	return result;
}

int virt_vcpu_get_state_group(virt_vcpu*vcpu,virt_state_group group,void*state,size_t size){
	if(!vcpu||!state||!size)return EINVAL;
	const virt_engine_ops*ops=vcpu->vm->engine->ops;
	if(!ops->get_state_group)return ENOTSUP;
	if(!take_cpu(vcpu))return EBUSY;
	int result=ops->get_state_group(vcpu->backend,group,state,size);
	__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
	return result;
}

int virt_vcpu_set_state_group(virt_vcpu*vcpu,virt_state_group group,const void*state,size_t size){
	if(!vcpu||!state||!size)return EINVAL;
	const virt_engine_ops*ops=vcpu->vm->engine->ops;
	if(!ops->set_state_group)return ENOTSUP;
	if(!take_cpu(vcpu))return EBUSY;
	uintn_t flags=spinlock_lock_irqsave(&vcpu->vm->lock);
	int result=vcpu->vm->stopped?ESHUTDOWN:0;
	spinlock_unlock_irqrestore(&vcpu->vm->lock,flags);
	if(!result)result=ops->set_state_group(vcpu->backend,group,state,size);
	__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
	return result;
}

int virt_vcpu_run(virt_vcpu*vcpu,unsigned budget_us,virt_exit*exit){
	return virt_vcpu_run_flags(vcpu,budget_us,0,exit);
}

int virt_vcpu_run_flags(virt_vcpu*vcpu,unsigned budget_us,unsigned run_flags,virt_exit*exit){
	if(!vcpu||!exit)return EINVAL;
	if(vcpu->vm->info.run_model==VIRT_RUN_BOUNDED){
		if(!budget_us||budget_us>vcpu->vm->info.max_budget_us)return EINVAL;
	}else if(budget_us)return ENOTSUP;
	unsigned known=VIRT_RUN_UNCHANGED_TRANSLATION_WRITES|VIRT_RUN_ARM64_NV_EL2|VIRT_RUN_ARM64_NV_FAULT_TRAPS|
		VIRT_RUN_ARM64_NV_AT|VIRT_RUN_ARM64_NV_REGISTERS|VIRT_RUN_ARM64_NV_SCTLR_WRITES|
		VIRT_RUN_ARM64_NV_ZERO_VBAR|VIRT_RUN_ARM64_NV_RESTORE_VBAR|VIRT_RUN_ARM64_NV_AT_TRANSLATION_FAULTS|
		VIRT_RUN_ARM64_NV_CONTEXT|VIRT_RUN_ARM64_NV_LOWER_CONTROLS|VIRT_RUN_ARM64_NV_LOWER_WRITES|VIRT_RUN_ARM64_NATIVE_POU;
	if(run_flags&~known)return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NATIVE_POU)&&(run_flags&VIRT_RUN_ARM64_NV_EL2))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_EL2)&&(run_flags&VIRT_RUN_UNCHANGED_TRANSLATION_WRITES))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_FAULT_TRAPS)&&!(run_flags&VIRT_RUN_ARM64_NV_EL2))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_AT)&&!(run_flags&VIRT_RUN_ARM64_NV_EL2))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_REGISTERS)&&!(run_flags&VIRT_RUN_ARM64_NV_EL2))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_SCTLR_WRITES)&&!(run_flags&VIRT_RUN_ARM64_NV_EL2))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_ZERO_VBAR)&&!(run_flags&VIRT_RUN_ARM64_NV_EL2))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_RESTORE_VBAR)&&!(run_flags&VIRT_RUN_ARM64_NV_EL2))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_CONTEXT)&&!(run_flags&VIRT_RUN_ARM64_NV_EL2))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_LOWER_CONTROLS)&&!(run_flags&VIRT_RUN_ARM64_NV_EL2))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_LOWER_WRITES)&&!(run_flags&VIRT_RUN_ARM64_NV_LOWER_CONTROLS))return EINVAL;
	unsigned fault_required=VIRT_RUN_ARM64_NV_EL2|VIRT_RUN_ARM64_NV_AT;
	if((run_flags&VIRT_RUN_ARM64_NV_AT_TRANSLATION_FAULTS)&&(run_flags&fault_required)!=fault_required)return EINVAL;
	if(run_flags&&!vcpu->vm->engine->ops->run_flags)return ENOTSUP;
	if((run_flags&VIRT_RUN_ARM64_NATIVE_POU)&&!(vcpu->vm->info.features&VIRT_ENGINE_ARM64_NATIVE_POU))return ENOTSUP;
	if((run_flags&VIRT_RUN_UNCHANGED_TRANSLATION_WRITES)&&!(vcpu->vm->info.features&VIRT_ENGINE_UNCHANGED_TRANSLATION_WRITES))return ENOTSUP;
	if((run_flags&VIRT_RUN_ARM64_NV_EL2)&&!(vcpu->vm->info.features&VIRT_ENGINE_ARM64_NV_EL2))return ENOTSUP;
	if((run_flags&VIRT_RUN_ARM64_NV_FAULT_TRAPS)&&!(vcpu->vm->info.features&VIRT_ENGINE_ARM64_NV_FAULT_TRAPS))return ENOTSUP;
	if((run_flags&VIRT_RUN_ARM64_NV_AT)&&!(vcpu->vm->info.features&VIRT_ENGINE_ARM64_NV_AT))return ENOTSUP;
	if((run_flags&VIRT_RUN_ARM64_NV_REGISTERS)&&!(vcpu->vm->info.features&VIRT_ENGINE_ARM64_NV_REGISTERS))return ENOTSUP;
	if((run_flags&VIRT_RUN_ARM64_NV_SCTLR_WRITES)&&!(vcpu->vm->info.features&VIRT_ENGINE_ARM64_NV_SCTLR_WRITES))return ENOTSUP;
	if((run_flags&VIRT_RUN_ARM64_NV_ZERO_VBAR)&&!(vcpu->vm->info.features&VIRT_ENGINE_ARM64_NV_ZERO_VBAR))return ENOTSUP;
	if((run_flags&VIRT_RUN_ARM64_NV_RESTORE_VBAR)&&!(vcpu->vm->info.features&VIRT_ENGINE_ARM64_NV_RESTORE_VBAR))return ENOTSUP;
	if((run_flags&VIRT_RUN_ARM64_NV_CONTEXT)&&!(vcpu->vm->info.features&VIRT_ENGINE_ARM64_NV_CONTEXT))return ENOTSUP;
	unsigned lower=VIRT_RUN_ARM64_NV_LOWER_CONTROLS|VIRT_RUN_ARM64_NV_LOWER_WRITES;
	if((run_flags&lower)&&!(vcpu->vm->info.features&VIRT_ENGINE_ARM64_NV_LOWER_CONTROLS))return ENOTSUP;
	if((run_flags&VIRT_RUN_ARM64_NV_AT_TRANSLATION_FAULTS)&&!(vcpu->vm->info.features&VIRT_ENGINE_ARM64_NV_AT_TRANSLATION_FAULTS))return ENOTSUP;
	virt_vcpu_ref(vcpu);
	if(!take_cpu(vcpu)){
		virt_vcpu_unref(vcpu);
		return EBUSY;
	}
	virt_vm*vm=vcpu->vm;
	memzero(exit,sizeof(*exit));
	int result=0;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	exit->memory_generation=virt_memory_view_generation(vm->memory);
	if(vm->engine_error)result=vm->engine_error;
	else if(vm->stopped||__atomic_load_n(&vcpu->stopped,__ATOMIC_ACQUIRE))exit->reason=VIRT_EXIT_CANCELLED;
	else if(vm->updating)result=EBUSY;
	else if(vm->revoked||vm->invalidating)result=EAGAIN;
	else vm->active++;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(!result&&exit->reason!=VIRT_EXIT_CANCELLED){
		if(run_flags)result=vm->engine->ops->run_flags(vcpu->backend,budget_us,run_flags,exit);
		else result=vm->engine->ops->run(vcpu->backend,budget_us,exit);
		if(__atomic_load_n(&vcpu->stopped,__ATOMIC_ACQUIRE))exit->reason=VIRT_EXIT_CANCELLED;
		flags=spinlock_lock_irqsave(&vm->lock);
		exit->memory_invalidated=vm->revoked||vm->invalidating;
		if(!--vm->active)wait_queue_wake_all(&vm->quiescent);
		spinlock_unlock_irqrestore(&vm->lock,flags);
	}
	__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
	virt_vcpu_unref(vcpu);
	return result;
}

int virt_vcpu_complete_mmio(virt_vcpu*vcpu,uint64_t data,bool fault){
	if(!vcpu)return EINVAL;
	if (virt_vm_capability(vcpu->vm, VIRT_CAP_MMIO_COMPLETION) &&
	    !vcpu->vm->engine->ops->frontend_exit)
		return ENOTSUP;
	if (!vcpu->vm->engine->ops->complete_mmio)
		return ENOTSUP;
	if(!take_cpu(vcpu))return EBUSY;
	int result=vcpu->vm->engine->ops->complete_mmio(vcpu->backend,data,fault);
	__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
	return result;
}

int virt_vcpu_boot(virt_vcpu *vcpu, const virt_boot *boot)
{
	if (!vcpu || !boot)
		return EINVAL;
	const virt_engine_ops *ops = vcpu->vm->engine->ops;
	if (!ops->boot_vcpu)
		return ENOTSUP;
	if (!take_cpu(vcpu))
		return EBUSY;
	int error = ops->boot_vcpu(vcpu->backend, boot);
	__atomic_store_n(&vcpu->busy, 0, __ATOMIC_RELEASE);
	return error;
}

int virt_vcpu_frontend_exit(virt_vcpu *vcpu, virt_exit *exit)
{
	if (!vcpu || !exit)
		return EINVAL;
	const virt_engine_ops *ops = vcpu->vm->engine->ops;
	if (!ops->frontend_exit)
		return 0;
	if (!take_cpu(vcpu))
		return EBUSY;
	int error = ops->frontend_exit(vcpu->backend, exit);
	__atomic_store_n(&vcpu->busy, 0, __ATOMIC_RELEASE);
	return error;
}

void virt_vcpu_stop(virt_vcpu*vcpu){
	if(!vcpu)return;
	__atomic_store_n(&vcpu->stopped,true,__ATOMIC_RELEASE);
	vcpu->vm->engine->ops->stop(vcpu->backend);
}

int virt_vcpu_set_interrupt(virt_vcpu*vcpu,virt_cpu_line line,bool asserted){
	if(!vcpu||(line!=VIRT_CPU_IRQ&&line!=VIRT_CPU_FIQ))return EINVAL;
	virt_vm*vm=vcpu->vm;
	if(!(vm->info.features&VIRT_ENGINE_CPU_IRQ_LINES)||!vm->engine->ops->set_interrupt)return ENOTSUP;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	int result=ESHUTDOWN;
	if(!vm->stopped)result=vm->engine->ops->set_interrupt(vcpu->backend,line,asserted);
	spinlock_unlock_irqrestore(&vm->lock,flags);
	return result;
}
