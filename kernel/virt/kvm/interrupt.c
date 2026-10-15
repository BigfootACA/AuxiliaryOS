/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kvm-private.h"
#include<errno.h>

int kvm_irq_line(kvm_vm*vm,mm_struct*mm,uint64_t address){
	struct kvm_irq_level request;
	if(mm_copy_from_user(mm,&request,address,sizeof(request)))return EFAULT;
	unsigned type=(request.irq>>KVM_ARM_IRQ_TYPE_SHIFT)&KVM_ARM_IRQ_TYPE_MASK;
	unsigned id=(request.irq>>KVM_ARM_IRQ_VCPU_SHIFT)&KVM_ARM_IRQ_VCPU_MASK;
	id+=((request.irq>>KVM_ARM_IRQ_VCPU2_SHIFT)&KVM_ARM_IRQ_VCPU2_MASK)*(KVM_ARM_IRQ_VCPU_MASK+1U);
	unsigned line=(request.irq>>KVM_ARM_IRQ_NUM_SHIFT)&KVM_ARM_IRQ_NUM_MASK;
	int locked=mutex_lock(&vm->control);
	if(locked)return locked;
	if(vm->vgic){
		int result=EINVAL;
		if(type==KVM_ARM_IRQ_TYPE_CPU)result=ENXIO;
		else if(type==KVM_ARM_IRQ_TYPE_SPI&&line>=32)result=arm_vgic_set_level(vm->vgic,0,line,!!request.level);
		else if(type==KVM_ARM_IRQ_TYPE_PPI&&line>=16&&line<32){
			if(line==vm->timer_irqs[KVM_TIMER_PHYSICAL]||line==vm->timer_irqs[KVM_TIMER_VIRTUAL])result=EINVAL;
			else result=arm_vgic_set_level(vm->vgic,id,line,!!request.level);
		}
		mutex_unlock(&vm->control);
		return result;
	}
	if(type==KVM_ARM_IRQ_TYPE_SPI||type==KVM_ARM_IRQ_TYPE_PPI){
		mutex_unlock(&vm->control);
		return ENXIO;
	}
	if(type!=KVM_ARM_IRQ_TYPE_CPU||line>KVM_ARM_IRQ_CPU_FIQ||id>=ARRAY_SIZE(vm->cpus)){
		mutex_unlock(&vm->control);
		return EINVAL;
	}
	uintn_t flags=spinlock_lock_irqsave(&vm->power_lock);
	kvm_cpu*cpu=vm->cpus[id];
	int error=EINVAL;
	if(!cpu)goto done;
	virt_cpu_line input=line==KVM_ARM_IRQ_CPU_IRQ?VIRT_CPU_IRQ:VIRT_CPU_FIQ;
	error=virt_vcpu_set_interrupt(cpu->core,input,!!request.level);
	if(error)goto done;
	unsigned mask=1U<<input;
	if(request.level){
		cpu->interrupt_lines|=mask;
		cpu->waiting=false;
		if(cpu->power==KVM_POWER_SUSPENDED)cpu->power=KVM_POWER_RUNNABLE;
		wait_queue_wake_all(&cpu->wake);
	}else cpu->interrupt_lines&=~mask;
done:
	spinlock_unlock_irqrestore(&vm->power_lock,flags);
	mutex_unlock(&vm->control);
	return error;
}
