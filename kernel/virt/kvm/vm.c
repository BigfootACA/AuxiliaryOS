/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kvm-private.h"
#include<fcntl.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

kvm_vm*kvm_vm_ref(kvm_vm*vm){
	if(vm)__atomic_add_fetch(&vm->refs,1,__ATOMIC_RELAXED);
	return vm;
}

void kvm_vm_unref(kvm_vm*vm){
	if(!vm||__atomic_sub_fetch(&vm->refs,1,__ATOMIC_ACQ_REL))return;
	for(unsigned id=0;id<ARM64_NATIVE_MAX_VCPUS;id++)kvm_destroy_cpu(vm->cpus[id]);
	arm_vgic_destroy(vm->vgic);
	arm64_guest_cpu_destroy(vm->model);
	virt_user_memory_unref(vm->source);
	virt_vm_unref(vm->core);
	free(vm);
}

static int close_vm(file*fo){
	kvm_vm_unref(fo->private);
	fo->private=NULL;
	return 0;
}

static int memory_region(kvm_vm*vm,mm_struct*mm,uint64_t address){
	struct kvm_userspace_memory_region region;
	if(mm_copy_from_user(mm,&region,address,sizeof(region)))return EFAULT;
	if(region.slot>=VIRT_MEMORY_SLOT_COUNT||region.flags&~KVM_MEM_READONLY)return EINVAL;
	if(region.userspace_addr>UINTPTR_MAX||region.memory_size>UINT64_MAX-region.guest_phys_addr||
		region.guest_phys_addr>=(UINT64_C(1)<<vm->info.max_ipa_bits)||
		region.memory_size>(UINT64_C(1)<<vm->info.max_ipa_bits)-region.guest_phys_addr||
		region.memory_size>UINTN_MAX-region.userspace_addr)return EINVAL;
#if UINTPTR_MAX<UINT64_MAX
	if(region.memory_size>SIZE_MAX)return EOVERFLOW;
#endif
	virt_user_region old;
	int checked=virt_user_memory_get_slot(vm->source,region.slot,&old);
	if(checked)return checked;
	if(old.size&&region.memory_size&&old.size!=region.memory_size)return EINVAL;
	if(region.memory_size&&kvm_vgic_memory_conflict(vm,region.guest_phys_addr,region.memory_size))return EINVAL;
	virt_user_region source={
		.guest=region.guest_phys_addr,
		.user=region.userspace_addr,
		.size=region.memory_size,
		.access=VIRT_MEMORY_READ|VIRT_MEMORY_EXECUTE,
	};
	if(!(region.flags&KVM_MEM_READONLY))source.access|=VIRT_MEMORY_WRITE;
	int result=virt_user_memory_define_slot(vm->source,region.slot,&source);
	if(result==EEXIST)result=EINVAL;
	return result;
}

static int vm_ioctl(file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result){
	kvm_vm*vm=fo->private;
	if(!virt_user_memory_matches_mm(vm->source,mm))return EIO;
	switch(action){
		case KVM_CREATE_VCPU:
			if(value>=vm->info.max_vcpus)return EINVAL;
			return kvm_create_cpu(vm,value,result);
		case KVM_CHECK_EXTENSION:return kvm_capability(&vm->info,value,result);
		case KVM_IRQ_LINE:return kvm_irq_line(vm,mm,value);
		case KVM_CREATE_DEVICE:return kvm_device_create(vm,mm,value,false);
		case KVM_CREATE_IRQCHIP:
			if(value)return EINVAL;
			return kvm_device_create(vm,mm,0,true);
		case KVM_SET_USER_MEMORY_REGION:{
			int error=mutex_lock(&vm->control);
			if(error)return error;
			error=memory_region(vm,mm,value);
			mutex_unlock(&vm->control);
			return error;
		}
		case KVM_ARM_PREFERRED_TARGET:{
			struct kvm_vcpu_init init={.target=KVM_ARM_TARGET_GENERIC_V8};
			return mm_copy_to_user(mm,value,&init,sizeof(init))?EFAULT:0;
		}
		default:return EINVAL;
	}
}

int kvm_no_map(file*fo,mm_struct*mm,uintn_t address,off_t offset,size_t length,uint32_t prot,uint32_t flags){
	(void)fo;(void)mm;(void)address;(void)offset;(void)length;(void)prot;(void)flags;
	return ENODEV;
}

static const file_operations vm_ops={.close=close_vm,.ioctl=vm_ioctl,.map_user=kvm_no_map};

int kvm_create_vm(mm_struct*mm,uint64_t type,intn_t*result){
	if(!mm||type&~KVM_VM_TYPE_ARM_IPA_SIZE_MASK)return EINVAL;
	unsigned bits=type?type:40;
	virt_engine_info info;
	if(virt_engine_query(arm64_native_engine_kind(),&info))return ENODEV;
	if(info.architecture!=VIRT_ARCH_ARM64||info.state_size!=sizeof(arm64_native_state))return ENODEV;
	if(bits<info.min_ipa_bits||bits>info.max_ipa_bits)return EINVAL;
	int fd=fd_reserve(0);
	if(fd<0)return -fd;
	kvm_vm*vm=zalloc(sizeof(*vm));
	file*fo=NULL;
	int error=ENOMEM;
	if(!vm)goto fail;
	vm->refs=1;
	vm->info=info;
	vm->model=arm64_guest_cpu_create(bits,!!(info.features&VIRT_ENGINE_ARM_GIC_SYSREGS));
	if(!vm->model)goto fail;
	mutex_init(&vm->control,"kvm-vm");
	spinlock_init(&vm->power_lock);
	vm->timer_irqs[KVM_TIMER_PHYSICAL]=30;
	vm->timer_irqs[KVM_TIMER_VIRTUAL]=27;
	vm->core=virt_vm_create(info.kind,bits);
	if(!vm->core){
		error=errno?:ENOMEM;
		goto fail;
	}
	vm->source=virt_user_memory_create(mm,vm->core);
	if(!vm->source){
		error=errno?:ENOMEM;
		goto fail;
	}
	fo=file_new();
	if(!fo)goto fail;
	strlcpy(fo->name,"kvm-vm",sizeof(fo->name));
	fo->flags=FILE_RW;
	fo->mode=0600;
	fo->ops=&vm_ops;
	fo->private=vm;
	error=fd_install_reserved(fd,fo,FD_CLOEXEC);
	if(error<0){
		error=-error;
		file_unref(fo);
		vm=NULL;
		goto fail;
	}
	*result=fd;
	return 0;
fail:
	fd_unreserve(fd);
	kvm_vm_unref(vm);
	return error;
}
