/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"vmm.h"
#include<sys/ioctl.h>
#include<sys/mman.h>
#include<fcntl.h>
#include<unistd.h>

vmm_machine*vmm_active;

int vmm_set(int cpu,uint64_t id,uint64_t value){
	struct kvm_one_reg reg={.id=id,.addr=(uintptr_t)&value};
	return ioctl(cpu,KVM_SET_ONE_REG,&reg);
}

uint64_t vmm_get(int cpu,uint64_t id){
	uint64_t value=0;
	struct kvm_one_reg reg={.id=id,.addr=(uintptr_t)&value};
	ioctl(cpu,KVM_GET_ONE_REG,&reg);
	return value;
}

void vmm_initialize(vmm_machine*machine){
	machine->device=machine->fd=machine->gic=-1;
	machine->ram=MAP_FAILED;
	for(unsigned id=0;id<VMM_MAX_CPUS;id++){
		machine->cpus[id].id=id;
		machine->cpus[id].machine=machine;
		machine->cpus[id].fd=-1;
		machine->cpus[id].run=MAP_FAILED;
	}
	machine->uart_lock=(pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
	vmm_uart_initialize(machine);
}

static int attribute(int fd,unsigned group,uint64_t index,void*value){
	struct kvm_device_attr attr={.group=group,.attr=index,.addr=(uintptr_t)value};
	return ioctl(fd,KVM_SET_DEVICE_ATTR,&attr);
}

int vmm_create(vmm_machine*machine){
	machine->device=open("/dev/kvm",O_RDWR|O_CLOEXEC);
	if(machine->device<0)return -1;
	machine->fd=ioctl(machine->device,KVM_CREATE_VM,0);
	if(machine->fd<0)return -1;
	struct kvm_userspace_memory_region region={
		.guest_phys_addr=GUEST_RAM,
		.memory_size=GUEST_SIZE,
		.userspace_addr=(uintptr_t)machine->ram,
	};
	if(ioctl(machine->fd,KVM_SET_USER_MEMORY_REGION,&region))return -1;
	for(unsigned id=0;id<machine->cpu_count;id++){
		vmm_cpu*cpu=&machine->cpus[id];
		cpu->fd=ioctl(machine->fd,KVM_CREATE_VCPU,id);
		if(cpu->fd<0)return -1;
		struct kvm_vcpu_init init={.target=KVM_ARM_TARGET_GENERIC_V8,.features={1U<<KVM_ARM_VCPU_PSCI_0_2}};
		if(id)init.features[0]|=1U<<KVM_ARM_VCPU_POWER_OFF;
		if(ioctl(cpu->fd,KVM_ARM_VCPU_INIT,&init))return -1;
		cpu->run=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_SHARED,cpu->fd,0);
		if(cpu->run==MAP_FAILED)return -1;
	}
	struct kvm_create_device create={.type=machine->gic_kind==VMM_GIC_V3?KVM_DEV_TYPE_ARM_VGIC_V3:KVM_DEV_TYPE_ARM_VGIC_V2};
	if(ioctl(machine->fd,KVM_CREATE_DEVICE,&create))return -1;
	machine->gic=create.fd;
	bool v3=machine->gic_kind==VMM_GIC_V3;
	uint64_t address=GUEST_DIST;
	unsigned type=v3?KVM_VGIC_V3_ADDR_TYPE_DIST:KVM_VGIC_V2_ADDR_TYPE_DIST;
	if(attribute(machine->gic,KVM_DEV_ARM_VGIC_GRP_ADDR,type,&address))return -1;
	address=v3?GUEST_REDIST:GUEST_GICC;
	type=v3?KVM_VGIC_V3_ADDR_TYPE_REDIST:KVM_VGIC_V2_ADDR_TYPE_CPU;
	if(attribute(machine->gic,KVM_DEV_ARM_VGIC_GRP_ADDR,type,&address))return -1;
	if(attribute(machine->gic,KVM_DEV_ARM_VGIC_GRP_CTRL,KVM_DEV_ARM_VGIC_CTRL_INIT,NULL))return -1;
	if(vmm_set(machine->cpus[0].fd,CORE(regs.pc),machine->entry))return -1;
	return vmm_set(machine->cpus[0].fd,CORE(regs.regs[0]),GUEST_RAM+GUEST_DTB);
}

void vmm_destroy(vmm_machine*machine){
	for(unsigned id=0;id<VMM_MAX_CPUS;id++){
		vmm_cpu*cpu=&machine->cpus[id];
		if(cpu->run!=MAP_FAILED)munmap(cpu->run,4096);
		if(cpu->fd>=0)close(cpu->fd);
	}
	if(machine->gic>=0)close(machine->gic);
	if(machine->fd>=0)close(machine->fd);
	if(machine->device>=0)close(machine->device);
	if(machine->ram!=MAP_FAILED)munmap(machine->ram,GUEST_SIZE);
	pthread_mutex_destroy(&machine->uart_lock);
}
