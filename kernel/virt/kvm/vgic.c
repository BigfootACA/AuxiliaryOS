/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kvm-private.h"
#include<errno.h>

/* The VM control mutex serializes configuration. This admission flag also
 * freezes new KVM_RUN calls while migration registers are accessed. */
int kvm_config_begin(kvm_vm*vm){
	uintn_t flags=spinlock_lock_irqsave(&vm->power_lock);
	int result=0;
	if(vm->active_runs||vm->device_updating)result=EBUSY;
	else vm->device_updating=true;
	spinlock_unlock_irqrestore(&vm->power_lock,flags);
	return result;
}

void kvm_config_end(kvm_vm*vm){
	uintn_t flags=spinlock_lock_irqsave(&vm->power_lock);
	vm->device_updating=false;
	spinlock_unlock_irqrestore(&vm->power_lock,flags);
}

bool kvm_vgic_memory_conflict(kvm_vm*vm,uint64_t start,uint64_t size){
	return vm->vgic&&arm_vgic_overlaps(vm->vgic,start,size);
}

int kvm_vgic_validate_memory(kvm_vm*vm){
	for(unsigned id=0;id<VIRT_MEMORY_SLOT_COUNT;id++){
		virt_user_region region;
		int result=virt_user_memory_get_slot(vm->source,id,&region);
		if(result)return result;
		if(region.size&&kvm_vgic_memory_conflict(vm,region.guest,region.size))return EINVAL;
	}
	return 0;
}

int kvm_vgic_prepare(kvm_vm*vm){
	if(!vm->vgic||arm_vgic_initialized(vm->vgic))return 0;
	int result=kvm_config_begin(vm);
	if(result)return result;
	result=kvm_vgic_validate_memory(vm);
	if(!result)result=arm_vgic_initialize(vm->vgic);
	kvm_config_end(vm);
	return result;
}

int kvm_vgic_output(void*owner,unsigned id,bool irq,bool fiq){
	kvm_vm*vm=owner;
	if(id>=ARRAY_SIZE(vm->cpus))return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&vm->power_lock);
	kvm_cpu*cpu=vm->cpus[id];
	int result=EINVAL;
	if(!cpu)goto done;
	unsigned levels=(irq?1U<<VIRT_CPU_IRQ:0)|(fiq?1U<<VIRT_CPU_FIQ:0);
	result=0;
	for(virt_cpu_line line=VIRT_CPU_IRQ;line<=VIRT_CPU_FIQ;line++){
		unsigned bit=1U<<line;
		if(!((cpu->interrupt_lines^levels)&bit))continue;
		result=virt_vcpu_set_interrupt(cpu->core,line,!!(levels&bit));
		if(result)goto done;
		cpu->interrupt_lines=(cpu->interrupt_lines&~bit)|(levels&bit);
	}
	if(levels){
		cpu->waiting=false;
		if(cpu->power==KVM_POWER_SUSPENDED)cpu->power=KVM_POWER_RUNNABLE;
		wait_queue_wake_all(&cpu->wake);
	}
done:
	spinlock_unlock_irqrestore(&vm->power_lock,flags);
	return result;
}

int kvm_mpidr_write(kvm_cpu*cpu,arm64_native_state*state,uint64_t value){
	if(value&~UINT64_C(0xffc1ffffff))return EINVAL;
	value|=UINT64_C(1)<<31;
	kvm_vm*vm=cpu->owner;
	int result=mutex_lock(&vm->control);
	if(result)return result;
	result=kvm_config_begin(vm);
	if(result)goto unlock;
	if(cpu->ran){
		result=EBUSY;
		goto finish;
	}
	uintn_t flags=spinlock_lock_irqsave(&vm->power_lock);
	for(unsigned id=0;id<ARRAY_SIZE(vm->cpus);id++){
		kvm_cpu*other=vm->cpus[id];
		if(other&&other!=cpu&&(other->mpidr&ARM_VGIC_MPIDR_MASK)==(value&ARM_VGIC_MPIDR_MASK))result=EINVAL;
	}
	spinlock_unlock_irqrestore(&vm->power_lock,flags);
	if(result)goto finish;
	if(vm->vgic){
		result=arm_vgic_set_mpidr(vm->vgic,cpu->id,value);
		if(result==EEXIST)result=EINVAL;
		if(result)goto finish;
	}
	state->sys[NATIVE_MPIDR]=value;
	result=virt_vcpu_set_state(cpu->core,state,sizeof(*state));
	if(result){
		if(vm->vgic)arm_vgic_set_mpidr(vm->vgic,cpu->id,cpu->mpidr);
	}else{
		flags=spinlock_lock_irqsave(&vm->power_lock);
		cpu->mpidr=value;
		spinlock_unlock_irqrestore(&vm->power_lock,flags);
	}
finish:
	kvm_config_end(vm);
unlock:
	mutex_unlock(&vm->control);
	return result;
}

int kvm_cpu_device_attr(kvm_cpu*cpu,mm_struct*mm,uint64_t action,uint64_t address){
	struct kvm_device_attr attr;
	if(mm_copy_from_user(mm,&attr,address,sizeof(attr)))return EFAULT;
	if(attr.flags)return EINVAL;
	if(attr.group!=KVM_ARM_VCPU_TIMER_CTRL||attr.attr>KVM_ARM_VCPU_TIMER_IRQ_PTIMER)return ENXIO;
	if(action==KVM_HAS_DEVICE_ATTR)return 0;
	unsigned kind=attr.attr==KVM_ARM_VCPU_TIMER_IRQ_VTIMER?KVM_TIMER_VIRTUAL:KVM_TIMER_PHYSICAL;
	kvm_vm*vm=cpu->owner;
	int result=mutex_lock(&vm->control);
	if(result)return result;
	uint32_t irq=vm->timer_irqs[kind];
	if(action==KVM_GET_DEVICE_ATTR){
		result=mm_copy_to_user(mm,attr.addr,&irq,sizeof(irq))?EFAULT:0;
		goto done;
	}
	if(action!=KVM_SET_DEVICE_ATTR){
		result=EINVAL;
		goto done;
	}
	if(mm_copy_from_user(mm,&irq,attr.addr,sizeof(irq))){
		result=EFAULT;
		goto done;
	}
	if(irq<16||irq>=32||irq==vm->timer_irqs[!kind]){
		result=EINVAL;
		goto done;
	}
	result=kvm_config_begin(vm);
	if(result)goto done;
	for(unsigned id=0;id<ARRAY_SIZE(vm->cpus);id++)if(vm->cpus[id]&&vm->cpus[id]->ran)result=EBUSY;
	if(!result)vm->timer_irqs[kind]=irq;
	kvm_config_end(vm);
done:
	mutex_unlock(&vm->control);
	return result;
}
