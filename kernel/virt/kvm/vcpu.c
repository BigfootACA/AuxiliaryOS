/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kvm-private.h"
#include<kernel/core/irq.h>
#include<fcntl.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<platform.h>
#include<irqflags.h>

void kvm_destroy_cpu(kvm_cpu*cpu){
	if(!cpu)return;
	virt_vcpu_unref(cpu->core);
	mm_pinned_unref(cpu->run_page);
	free(cpu);
}

static int close_cpu(file*fo){
	kvm_cpu*cpu=fo->private;
	if(cpu)kvm_vm_unref(cpu->owner);
	fo->private=NULL;
	return 0;
}

static int cpu_ioctl(file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result){
	kvm_cpu*cpu=fo->private;
	if(!virt_user_memory_matches_mm(cpu->owner->source,mm))return EIO;
	if(action==KVM_CHECK_EXTENSION)return kvm_capability(&cpu->owner->info,value,result);
	int error=mutex_lock(&cpu->control);
	if(error)return error;
	if(action==KVM_ARM_VCPU_INIT)error=kvm_cpu_init(cpu,mm,value);
	else if(!cpu->initialized)error=ENOEXEC;
	else switch(action){
		case KVM_GET_ONE_REG:error=kvm_one_reg(cpu,mm,value,false);break;
		case KVM_SET_ONE_REG:error=kvm_one_reg(cpu,mm,value,true);break;
		case KVM_GET_REG_LIST:error=kvm_reg_list(cpu,mm,value);break;
		case KVM_GET_MP_STATE:error=kvm_mp_state(cpu,mm,value,false);break;
		case KVM_SET_MP_STATE:error=kvm_mp_state(cpu,mm,value,true);break;
		case KVM_SET_DEVICE_ATTR:case KVM_GET_DEVICE_ATTR:case KVM_HAS_DEVICE_ATTR:
			error=kvm_cpu_device_attr(cpu,mm,action,value);break;
		case KVM_RUN:{
			if(value){
				error=EINVAL;
				break;
			}
			error=mutex_lock(&cpu->owner->control);
			if(error)break;
			error=kvm_vgic_prepare(cpu->owner);
			uintn_t flags=spinlock_lock_irqsave(&cpu->owner->power_lock);
			if(!error){
				if(cpu->owner->device_updating)error=EBUSY;
				else cpu->owner->active_runs++,cpu->ran=true;
			}
			spinlock_unlock_irqrestore(&cpu->owner->power_lock,flags);
			mutex_unlock(&cpu->owner->control);
			if(error)break;
			/* SVC enters with IRQ masked. A long KVM_RUN must still service
			 * host timers and devices; native EL2 entry masks its own window.
			 * irq_save() would mark the whole run atomic, yet it may block. */
			uintn_t interrupt_flags=arch_local_irq_save();
			arch_local_irq_enable();
			error=kvm_run_cpu(cpu);
			arch_local_irq_restore(interrupt_flags);
			int sampled=kvm_timer_publish(cpu);
			if(!error)error=sampled;
			flags=spinlock_lock_irqsave(&cpu->owner->power_lock);
			cpu->owner->active_runs--;
			spinlock_unlock_irqrestore(&cpu->owner->power_lock,flags);
			break;
		}
		default:error=EINVAL;break;
	}
	mutex_unlock(&cpu->control);
	return error;
}

static int cpu_map(file*fo,mm_struct*mm,uintn_t address,off_t offset,size_t length,uint32_t prot,uint32_t flags){
	kvm_cpu*cpu=fo->private;
	if(offset||!length||length>PAGE_SIZE||!(flags&VM_SHARED))return EINVAL;
	return mm_map_pinned_flags(mm,address,cpu->run_page,0,round_up(length,PAGE_SIZE),prot,flags&VM_FIXED);
}

const file_operations kvm_cpu_ops={.close=close_cpu,.ioctl=cpu_ioctl,.map_user=cpu_map};

int kvm_create_cpu(kvm_vm*vm,unsigned id,intn_t*result){
	if(id>=ARM64_NATIVE_MAX_VCPUS)return EINVAL;
	int fd=fd_reserve(0);
	if(fd<0)return -fd;
	int error=mutex_lock(&vm->control);
	if(error){
		fd_unreserve(fd);
		return error;
	}
	uint64_t bit=UINT64_C(1)<<(id%64);
	if(vm->cpu_ids[id/64]&bit){
		mutex_unlock(&vm->control);
		fd_unreserve(fd);
		return EEXIST;
	}
	if(vm->vgic&&arm_vgic_initialized(vm->vgic)){
		mutex_unlock(&vm->control);
		fd_unreserve(fd);
		return EBUSY;
	}
	uint64_t mpidr=(UINT64_C(1)<<31)|id;
	for(unsigned other=0;other<ARRAY_SIZE(vm->cpus);other++)if(vm->cpus[other]&&
		(vm->cpus[other]->mpidr&ARM_VGIC_MPIDR_MASK)==(mpidr&ARM_VGIC_MPIDR_MASK)){
		mutex_unlock(&vm->control);
		fd_unreserve(fd);
		return EINVAL;
	}
	vm->cpu_ids[id/64]|=bit;
	kvm_cpu*cpu=zalloc(sizeof(*cpu));
	if(!cpu){
		vm->cpu_ids[id/64]&=~bit;
		mutex_unlock(&vm->control);
		fd_unreserve(fd);
		return ENOMEM;
	}
	cpu->owner=vm;
	cpu->id=id;
	cpu->mpidr=mpidr;
	mutex_init(&cpu->control,"kvm-vcpu");
	cpu->wake=(wait_queue)wait_queue_initiator("kvm-vcpu-power");
	cpu->core=virt_vcpu_create(vm->core,id);
	file*fo=NULL;
	bool attached=false;
	error=ENOMEM;
	if(!cpu->core){
		error=errno?:ENOMEM;
		goto fail;
	}
	cpu->run_page=mm_pinned_alloc(0);
	if(!cpu->run_page)goto fail;
	if(vm->vgic){
		error=arm_vgic_attach_cpu(vm->vgic,id,mpidr);
		if(error)goto fail;
		attached=true;
	}
	error=ENOMEM;
	fo=file_new();
	if(!fo)goto fail;
	strlcpy(fo->name,"kvm-vcpu",sizeof(fo->name));
	fo->flags=FILE_RW;
	fo->mode=0600;
	fo->ops=&kvm_cpu_ops;
	fo->private=cpu;
	kvm_vm_ref(vm);
	error=fd_install_reserved(fd,fo,FD_CLOEXEC);
	if(error<0){
		error=-error;
		file_unref(fo);
		fo=NULL;
		goto fail;
	}
	uintn_t flags=spinlock_lock_irqsave(&vm->power_lock);
	vm->cpus[id]=cpu;
	spinlock_unlock_irqrestore(&vm->power_lock,flags);
	mutex_unlock(&vm->control);
	*result=fd;
	return 0;
fail:
	fd_unreserve(fd);
	if(attached)arm_vgic_detach_cpu(vm->vgic,id);
	vm->cpu_ids[id/64]&=~bit;
	mutex_unlock(&vm->control);
	kvm_destroy_cpu(cpu);
	return error;
}
