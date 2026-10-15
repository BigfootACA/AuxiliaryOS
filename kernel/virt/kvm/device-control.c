/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kvm-private.h"
#include<fcntl.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static bool known_register(arm_vgic_space space,unsigned offset,arm_vgic_kind kind){
	if(offset%4)return false;
	if(space==ARM_VGIC_CPU_INTERFACE){
		return offset<=0x28||(offset>=0xd0&&offset<=0xdc)||offset==0xfc||offset==0x1000;
	}
	if(space==ARM_VGIC_REDISTRIBUTOR){
		if(offset==0||offset==4||offset==8||offset==12||offset==0x10||offset==0x14||offset==0xffe8)return true;
		if(offset<0x10000)return false;
		offset-=0x10000;
	}
	return offset<=0x10||(offset>=0x80&&offset<0xd00)||offset==(kind==ARM_VGIC_V2?0xfe8:0xffe8)||
		(kind==ARM_VGIC_V3&&offset>=0x6000&&offset<0x8000)||
		(kind==ARM_VGIC_V2&&offset>=0xf00&&offset<0xf30);
}

static int cpu_index(kvm_vm*vm,const struct kvm_device_attr*attr,unsigned*id){
	uint32_t upper=attr->attr>>32;
	if(arm_vgic_type(vm->vgic)==ARM_VGIC_V2){
		if(upper>255)return EINVAL;
		*id=upper;
		return *id<ARRAY_SIZE(vm->cpus)&&vm->cpus[*id]?0:EINVAL;
	}
	uint64_t mpidr=(upper&0xffffffU)|((uint64_t)(upper>>24)<<32);
	int result=arm_vgic_find_cpu(vm->vgic,mpidr,id);
	return result?EINVAL:0;
}

static int address_attr(kvm_vm*vm,mm_struct*mm,const struct kvm_device_attr*attr,uint64_t action){
	arm_vgic_kind kind=arm_vgic_type(vm->vgic);
	arm_vgic_region_kind region;
	switch(attr->attr){
		case KVM_VGIC_V2_ADDR_TYPE_DIST:if(kind!=ARM_VGIC_V2)return ENXIO;region=ARM_VGIC_DIST_REGION;break;
		case KVM_VGIC_V2_ADDR_TYPE_CPU:if(kind!=ARM_VGIC_V2)return ENXIO;region=ARM_VGIC_CPU_REGION;break;
		case KVM_VGIC_V3_ADDR_TYPE_DIST:if(kind!=ARM_VGIC_V3)return ENXIO;region=ARM_VGIC_DIST_REGION;break;
		case KVM_VGIC_V3_ADDR_TYPE_REDIST:if(kind!=ARM_VGIC_V3)return ENXIO;region=ARM_VGIC_REDIST_REGION;break;
		case KVM_VGIC_V3_ADDR_TYPE_REDIST_REGION:if(kind!=ARM_VGIC_V3)return ENXIO;region=ARM_VGIC_REDIST_REGIONS;break;
		default:return ENXIO;
	}
	if(action==KVM_HAS_DEVICE_ATTR)return 0;
	bool write=action==KVM_SET_DEVICE_ATTR;
	uint64_t value=0;
	if((write||region==ARM_VGIC_REDIST_REGIONS)&&mm_copy_from_user(mm,&value,attr->addr,sizeof(value)))return EFAULT;
	if(write){
		uint64_t base=value,size=kind==ARM_VGIC_V3?0x10000:0x1000;
		if(region==ARM_VGIC_CPU_REGION)size=0x2000;
		if(region==ARM_VGIC_REDIST_REGION){
			unsigned count=0;
			for(unsigned id=0;id<ARRAY_SIZE(vm->cpus);id++)if(vm->cpus[id])count++;
			size=MAX(count,1U)*UINT64_C(0x20000);
		}
		if(region==ARM_VGIC_REDIST_REGIONS){
			base=value&UINT64_C(0x000fffffffff0000);
			size=(value>>52)*UINT64_C(0x20000);
		}
		for(unsigned id=0;id<VIRT_MEMORY_SLOT_COUNT;id++){
			virt_user_region ram;
			int result=virt_user_memory_get_slot(vm->source,id,&ram);
			if(result)return result;
			if(ram.size&&size&&base<=UINT64_MAX-size&&base<ram.guest+ram.size&&ram.guest<base+size)return EINVAL;
		}
	}
	int result=arm_vgic_region(vm->vgic,region,&value,write);
	if(!result&&!write&&mm_copy_to_user(mm,attr->addr,&value,sizeof(value)))result=EFAULT;
	return result;
}

static int attribute(kvm_vm*vm,mm_struct*mm,const struct kvm_device_attr*attr,uint64_t action){
	bool write=action==KVM_SET_DEVICE_ATTR,probe=action==KVM_HAS_DEVICE_ATTR;
	arm_vgic_kind kind=arm_vgic_type(vm->vgic);
	if(attr->group==KVM_DEV_ARM_VGIC_GRP_ADDR)return address_attr(vm,mm,attr,action);
	if(attr->group==KVM_DEV_ARM_VGIC_GRP_NR_IRQS){
		if(probe)return 0;
		uint32_t count=0;
		if(write&&mm_copy_from_user(mm,&count,attr->addr,sizeof(count)))return EFAULT;
		int result=arm_vgic_nr_irqs(vm->vgic,&count,write);
		if(!result&&!write&&mm_copy_to_user(mm,attr->addr,&count,sizeof(count)))result=EFAULT;
		return result;
	}
	if(attr->group==KVM_DEV_ARM_VGIC_GRP_CTRL){
		if(attr->attr!=KVM_DEV_ARM_VGIC_CTRL_INIT)return ENXIO;
		if(probe)return 0;
		if(!write)return ENXIO;
		int result=kvm_vgic_validate_memory(vm);
		if(result)return result;
		return arm_vgic_initialize(vm->vgic);
	}
	unsigned id=0,offset=(uint32_t)attr->attr;
	arm_vgic_space space=ARM_VGIC_DISTRIBUTOR;
	switch(attr->group){
		case KVM_DEV_ARM_VGIC_GRP_DIST_REGS:
			if(kind==ARM_VGIC_V2&&cpu_index(vm,attr,&id))return EINVAL;
			break;
		case KVM_DEV_ARM_VGIC_GRP_CPU_REGS:
			if(kind!=ARM_VGIC_V2)return ENXIO;
			space=ARM_VGIC_CPU_INTERFACE;
			if(cpu_index(vm,attr,&id))return EINVAL;
			break;
		case KVM_DEV_ARM_VGIC_GRP_REDIST_REGS:
			if(kind!=ARM_VGIC_V3)return ENXIO;
			space=ARM_VGIC_REDISTRIBUTOR;
			if(cpu_index(vm,attr,&id))return EINVAL;
			break;
		case KVM_DEV_ARM_VGIC_GRP_CPU_SYSREGS:{
			if(kind!=ARM_VGIC_V3||offset&~KVM_DEV_ARM_VGIC_SYSREG_INSTR_MASK)return ENXIO;
			if(!arm_vgic_has_sysreg((uint16_t)offset,true))return ENXIO;
			if(cpu_index(vm,attr,&id))return EINVAL;
			if(probe)return 0;
			uint64_t value=0;
			if(write&&mm_copy_from_user(mm,&value,attr->addr,sizeof(value)))return EFAULT;
			int result=arm_vgic_sysreg(vm->vgic,id,(uint16_t)offset,&value,write,true);
			if(!result&&!write&&mm_copy_to_user(mm,attr->addr,&value,sizeof(value)))result=EFAULT;
			return result;
		}
		case KVM_DEV_ARM_VGIC_GRP_LEVEL_INFO:{
			if(kind!=ARM_VGIC_V3)return ENXIO;
			if((offset>>10)!=VGIC_LEVEL_INFO_LINE_LEVEL||(offset&31))return EINVAL;
			if(offset<32&&cpu_index(vm,attr,&id))return EINVAL;
			if(probe)return 0;
			uint32_t value=0;
			if(write&&mm_copy_from_user(mm,&value,attr->addr,sizeof(value)))return EFAULT;
			int result=arm_vgic_line_info(vm->vgic,id,offset,&value,write);
			if(!result&&!write&&mm_copy_to_user(mm,attr->addr,&value,sizeof(value)))result=EFAULT;
			return result;
		}
		default:return ENXIO;
	}
	if(!known_register(space,offset,kind))return ENXIO;
	if(probe)return 0;
	uint32_t value=0;
	if(write&&mm_copy_from_user(mm,&value,attr->addr,sizeof(value)))return EFAULT;
	int result=arm_vgic_register(vm->vgic,id,space,offset,&value,write);
	if(!result&&!write&&mm_copy_to_user(mm,attr->addr,&value,sizeof(value)))result=EFAULT;
	return result;
}

static int controller_ioctl(file*fo,uint64_t action,uint64_t address,mm_struct*mm,intn_t*result){
	(void)result;
	kvm_vm*vm=fo->private;
	if(!virt_user_memory_matches_mm(vm->source,mm))return EIO;
	if(action!=KVM_GET_DEVICE_ATTR&&action!=KVM_SET_DEVICE_ATTR&&action!=KVM_HAS_DEVICE_ATTR)return EINVAL;
	struct kvm_device_attr attr;
	if(mm_copy_from_user(mm,&attr,address,sizeof(attr)))return EFAULT;
	if(attr.flags)return EINVAL;
	int error=mutex_lock(&vm->control);
	if(error)return error;
	bool frozen=false;
	bool metadata=attr.group==KVM_DEV_ARM_VGIC_GRP_ADDR||attr.group==KVM_DEV_ARM_VGIC_GRP_NR_IRQS;
	if(action!=KVM_HAS_DEVICE_ATTR&&(action==KVM_SET_DEVICE_ATTR||!metadata)){
		error=kvm_config_begin(vm);
		if(error)goto done;
		frozen=true;
	}
	error=attribute(vm,mm,&attr,action);
	if(frozen)kvm_config_end(vm);
done:
	mutex_unlock(&vm->control);
	return error;
}

static int controller_close(file*fo){
	kvm_vm_unref(fo->private);
	fo->private=NULL;
	return 0;
}

static const file_operations controller_ops={.ioctl=controller_ioctl,.close=controller_close,.map_user=kvm_no_map};

int kvm_device_create(kvm_vm*vm,mm_struct*mm,uint64_t address,bool legacy){
	struct kvm_create_device request={.type=KVM_DEV_TYPE_ARM_VGIC_V2};
	if(!legacy&&mm_copy_from_user(mm,&request,address,sizeof(request)))return EFAULT;
	if(request.flags&~KVM_CREATE_DEVICE_TEST)return EINVAL;
	arm_vgic_kind kind;
	if(request.type==KVM_DEV_TYPE_ARM_VGIC_V2)kind=ARM_VGIC_V2;
	else if(request.type==KVM_DEV_TYPE_ARM_VGIC_V3&&(vm->info.features&VIRT_ENGINE_ARM_GIC_SYSREGS))kind=ARM_VGIC_V3;
	else return ENODEV;
	if(!(vm->info.features&VIRT_ENGINE_CPU_IRQ_LINES))return ENODEV;
	if(request.flags&KVM_CREATE_DEVICE_TEST)return 0;
	int result=mutex_lock(&vm->control);
	if(result)return result;
	bool frozen=false;
	arm_vgic*gic=NULL;
	file*fo=NULL;
	int fd=-1;
	if(vm->vgic){
		result=EEXIST;
		goto done;
	}
	result=kvm_config_begin(vm);
	if(result)goto done;
	frozen=true;
	if(kind==ARM_VGIC_V3){
		uint64_t pfr0;
		result=arm64_guest_cpu_read(vm->model,GUEST_PFR0,&pfr0);
		if(!result&&!((pfr0>>24)&15))result=EINVAL;
		if(result)goto done;
	}
	for(unsigned id=0;id<ARRAY_SIZE(vm->cpus);id++)if(vm->cpus[id]&&vm->cpus[id]->ran)result=EINVAL;
	if(result)goto done;
	virt_memory_view*memory=virt_vm_memory(vm->core);
	gic=arm_vgic_create(kind,virt_memory_view_ipa_bits(memory),kvm_vgic_output,vm);
	virt_memory_view_unref(memory);
	if(!gic){
		result=errno?:ENOMEM;
		goto done;
	}
	for(unsigned id=0;id<ARRAY_SIZE(vm->cpus);id++)if(vm->cpus[id]){
		result=arm_vgic_attach_cpu(gic,id,vm->cpus[id]->mpidr);
		if(result)goto done;
	}
	if(!legacy){
		fd=fd_reserve(0);
		if(fd<0){
			result=-fd;
			goto done;
		}
		fo=file_new();
		if(!fo){
			result=ENOMEM;
			goto done;
		}
		fo->ops=&controller_ops;
		fo->flags=FILE_RW;
		fo->mode=0600;
		strlcpy(fo->name,"kvm-vgic",sizeof(fo->name));
		request.fd=fd;
		if(mm_copy_to_user(mm,address,&request,sizeof(request))){
			result=EFAULT;
			goto done;
		}
		fo->private=kvm_vm_ref(vm);
		result=fd_install_reserved(fd,fo,FD_CLOEXEC);
		if(result<0){
			result=-result;
			goto done;
		}
		fo=NULL;
		fd=-1;
		result=0;
	}
	vm->vgic=gic;
	gic=NULL;
	for(unsigned id=0;id<ARRAY_SIZE(vm->cpus);id++)if(vm->cpus[id]){
		result=kvm_vgic_output(vm,id,false,false);
		if(result)break;
	}
done:
	if(fd>=0)fd_unreserve(fd);
	if(fo)file_unref(fo);
	arm_vgic_destroy(gic);
	if(frozen)kvm_config_end(vm);
	mutex_unlock(&vm->control);
	return result;
}
