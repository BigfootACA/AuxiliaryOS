/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The CPU model belongs to the VM; register mutation freezes all its CPUs. */

#include"kvm-private.h"
#include<errno.h>

#define CACHE_ID(_selector) (KVM_REG_ARM64|KVM_REG_SIZE_U32|KVM_REG_ARM_DEMUX|KVM_REG_ARM_DEMUX_ID_CCSIDR|(_selector))
#define MODEL_ID(_reg) (KVM_REG_ARM64|KVM_REG_SIZE_U64|KVM_REG_ARM64_SYSREG|(_reg))

static const uint16_t debug_registers[]={GUEST_MDSCR,GUEST_MDCCINT,GUEST_OSLSR};

unsigned kvm_model_reg_count(kvm_vm*vm){
	return arm64_guest_cpu_reg_count()+ARRAY_SIZE(debug_registers)+arm64_guest_cpu_cache_count(vm->model);
}

uint64_t kvm_model_reg_id(kvm_vm*vm,unsigned index){
	unsigned count=arm64_guest_cpu_reg_count();
	if(index<count)return MODEL_ID(arm64_guest_cpu_reg_id(index));
	index-=count;
	if(index<ARRAY_SIZE(debug_registers))return MODEL_ID(debug_registers[index]);
	unsigned selector;
	if(arm64_guest_cpu_cache_selector(vm->model,index-ARRAY_SIZE(debug_registers),&selector))return 0;
	return CACHE_ID(selector);
}

int kvm_model_one_reg(kvm_cpu*cpu,mm_struct*mm,const struct kvm_one_reg*reg,bool write){
	kvm_vm*vm=cpu->owner;
	uint64_t value=0,old=0;
	uint32_t cache=0;
	for(unsigned index=0;index<ARRAY_SIZE(debug_registers);index++)if(reg->id==MODEL_ID(debug_registers[index])){
		if(write&&mm_copy_from_user(mm,&value,reg->addr,sizeof(value)))return EFAULT;
		int error=arm64_guest_debug_access(&cpu->debug,debug_registers[index],&value,write,true);
		if(error||write)return error;
		return mm_copy_to_user(mm,reg->addr,&value,sizeof(value))?EFAULT:0;
	}
	bool demux=(reg->id&KVM_REG_ARM_COPROC_MASK)==KVM_REG_ARM_DEMUX;
	int result;
	if(demux){
		unsigned selector=reg->id&KVM_REG_ARM_DEMUX_VAL_MASK;
		if(reg->id!=CACHE_ID(selector))return ENOENT;
		result=arm64_guest_cpu_cache(vm->model,selector,&cache,false);
		value=cache;
	}else{
		if(reg->id!=MODEL_ID((uint16_t)reg->id))return ENOENT;
		result=arm64_guest_cpu_read(vm->model,(uint16_t)reg->id,&value);
	}
	if(result)return result;
	size_t size=demux?sizeof(cache):sizeof(value);
	if(!write)return mm_copy_to_user(mm,reg->addr,&value,size)?EFAULT:0;
	if(mm_copy_from_user(mm,&value,reg->addr,size))return EFAULT;
	result=mutex_lock(&vm->control);
	if(result)return result;
	result=kvm_config_begin(vm);
	if(result)goto unlock;
	if(demux){
		result=arm64_guest_cpu_cache(vm->model,reg->id&KVM_REG_ARM_DEMUX_VAL_MASK,&cache,false);
		old=cache;
	}else result=arm64_guest_cpu_read(vm->model,(uint16_t)reg->id,&old);
	if(result)goto finish;
	/* Invariant register restores are harmless even after a VM has run. */
	if(old!=value)for(unsigned id=0;id<ARRAY_SIZE(vm->cpus);id++)if(vm->cpus[id]&&vm->cpus[id]->ran){
		result=EBUSY;
		goto finish;
	}
	if(!demux&&reg->id==MODEL_ID(GUEST_PFR0)&&vm->vgic&&arm_vgic_type(vm->vgic)==ARM_VGIC_V3&&!((value>>24)&15)){
		result=EINVAL;
		goto finish;
	}
	if(demux){
		cache=(uint32_t)value;
		result=arm64_guest_cpu_cache(vm->model,reg->id&KVM_REG_ARM_DEMUX_VAL_MASK,&cache,true);
	}else result=arm64_guest_cpu_write(vm->model,(uint16_t)reg->id,value);
finish:
	kvm_config_end(vm);
unlock:
	mutex_unlock(&vm->control);
	return result;
}
