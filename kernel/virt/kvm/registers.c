/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kvm-private.h"
#include<errno.h>
#include<string.h>
#include<stddef.h>
#include<assert.h>

static_assert(sizeof(struct kvm_run)==2352,"Linux kvm_run layout");
static_assert(offsetof(struct kvm_run,mmio)==32,"Linux exit union offset");
static_assert(offsetof(struct kvm_run,s)==304,"Linux sync-reg offset");
static_assert(sizeof(struct kvm_regs)==864,"Linux ARM64 kvm_regs layout");
static_assert(offsetof(struct kvm_regs,fp_regs)==336,"Linux FPSIMD offset");

typedef struct bank_register{
	uint64_t id;
	arm64_native_sysreg bank;
}bank_register;

static const bank_register sysregs[]={
	{ARM64_SYS_REG(3,0,1,0,1),NATIVE_ACTLR},
	{ARM64_SYS_REG(3,0,1,0,2),NATIVE_CPACR},
	{ARM64_SYS_REG(3,0,13,0,1),NATIVE_CONTEXTIDR},
	{ARM64_SYS_REG(3,2,0,0,0),NATIVE_CSSELR},
	{ARM64_SYS_REG(3,0,10,2,0),NATIVE_MAIR},
	{ARM64_SYS_REG(3,0,10,3,0),NATIVE_AMAIR},
	{ARM64_SYS_REG(3,0,12,0,0),NATIVE_VBAR},
	{ARM64_SYS_REG(3,0,4,0,1),NATIVE_ELR},
	{ARM64_SYS_REG(3,0,4,0,0),NATIVE_SPSR},
	{ARM64_SYS_REG(3,0,5,2,0),NATIVE_ESR},
	{ARM64_SYS_REG(3,0,6,0,0),NATIVE_FAR},
	{ARM64_SYS_REG(3,0,7,4,0),NATIVE_PAR},
	{ARM64_SYS_REG(3,0,5,1,0),NATIVE_AFSR0},
	{ARM64_SYS_REG(3,0,5,1,1),NATIVE_AFSR1},
	{ARM64_SYS_REG(3,3,13,0,2),NATIVE_TPIDR0},
	{ARM64_SYS_REG(3,3,13,0,3),NATIVE_TPIDRRO},
	{ARM64_SYS_REG(3,0,13,0,4),NATIVE_TPIDR1},
	{ARM64_SYS_REG(3,0,14,1,0),NATIVE_CNTKCTL},
	{ARM64_SYS_REG(3,0,2,0,0),NATIVE_TTBR0},
	{ARM64_SYS_REG(3,0,2,0,1),NATIVE_TTBR1},
	{ARM64_SYS_REG(3,0,2,0,2),NATIVE_TCR},
	{ARM64_SYS_REG(3,0,1,0,0),NATIVE_SCTLR},
	{ARM64_SYS_REG(3,0,0,0,5),NATIVE_MPIDR},
};

static const uint64_t timer_regs[]={
	KVM_REG_ARM_PTIMER_CTL,KVM_REG_ARM_PTIMER_CVAL,KVM_REG_ARM_PTIMER_CNT,
	KVM_REG_ARM_TIMER_CTL,KVM_REG_ARM_TIMER_CVAL,KVM_REG_ARM_TIMER_CNT,
};

#define CORE64(_field) (KVM_REG_ARM64|KVM_REG_SIZE_U64|KVM_REG_ARM_CORE|KVM_REG_ARM_CORE_REG(_field))
#define CORE32(_field) (KVM_REG_ARM64|KVM_REG_SIZE_U32|KVM_REG_ARM_CORE|KVM_REG_ARM_CORE_REG(_field))
#define CORE128(_field) (KVM_REG_ARM64|KVM_REG_SIZE_U128|KVM_REG_ARM_CORE|KVM_REG_ARM_CORE_REG(_field))
#define KVM_CORE_REG_COUNT (31+3+2+KVM_NR_SPSR+32+2)
#define KVM_REG_COUNT (KVM_CORE_REG_COUNT+ARRAY_SIZE(sysregs)+ARRAY_SIZE(timer_regs))

static uint64_t reg_id(unsigned index){
	if(index<31)return CORE64(regs.regs[index]);
	index-=31;
	switch(index){
		case 0:return CORE64(regs.sp);
		case 1:return CORE64(regs.pc);
		case 2:return CORE64(regs.pstate);
		case 3:return CORE64(sp_el1);
		case 4:return CORE64(elr_el1);
		default:break;
	}
	index-=5;
	if(index<KVM_NR_SPSR)return CORE64(spsr[index]);
	index-=KVM_NR_SPSR;
	if(index<32)return CORE128(fp_regs.vregs[index]);
	index-=32;
	if(index==0)return CORE32(fp_regs.fpsr);
	if(index==1)return CORE32(fp_regs.fpcr);
	index-=2;
	if(index<ARRAY_SIZE(sysregs))return sysregs[index].id;
	return timer_regs[index-ARRAY_SIZE(sysregs)];
}

static void*reg_address(kvm_cpu*cpu,arm64_native_state*state,uint64_t id,size_t*size){
	*size=8;
	for(unsigned index=0;index<31;index++)if(id==CORE64(regs.regs[index]))return &state->x[index];
	if(id==CORE64(regs.sp))return &state->sp_el0;
	if(id==CORE64(regs.pc))return &state->pc;
	if(id==CORE64(regs.pstate))return &state->pstate;
	if(id==CORE64(sp_el1))return &state->sp_el1;
	if(id==CORE64(elr_el1))return &state->sys[NATIVE_ELR];
	if(id==CORE64(spsr[KVM_SPSR_EL1]))return &state->sys[NATIVE_SPSR];
	for(unsigned index=1;index<KVM_NR_SPSR;index++)if(id==CORE64(spsr[index]))return &cpu->compat_spsr[index-1];
	for(unsigned index=0;index<32;index++)if(id==CORE128(fp_regs.vregs[index])){
		*size=16;
		return &state->q[index];
	}
	if(id==CORE32(fp_regs.fpsr)){
		*size=4;
		return &state->fpsr;
	}
	if(id==CORE32(fp_regs.fpcr)){
		*size=4;
		return &state->fpcr;
	}
	for(unsigned index=0;index<ARRAY_SIZE(sysregs);index++)if(id==sysregs[index].id)return &state->sys[sysregs[index].bank];
	return NULL;
}

int kvm_one_reg(kvm_cpu*cpu,mm_struct*mm,uint64_t address,bool write){
	struct kvm_one_reg reg;
	if(mm_copy_from_user(mm,&reg,address,sizeof(reg)))return EFAULT;
	if((reg.id&KVM_REG_ARCH_MASK)!=KVM_REG_ARM64)return EINVAL;
	int model=kvm_model_one_reg(cpu,mm,&reg,write);
	if(model!=ENOENT)return model;
	arm64_native_state state;
	int error=virt_vcpu_get_state(cpu->core,&state,sizeof(state));
	if(error)return error;
	if(kvm_timer_is_reg(reg.id)){
		uint64_t value=0;
		if(write&&mm_copy_from_user(mm,&value,reg.addr,sizeof(value)))return EFAULT;
		error=kvm_timer_access(cpu,&state,reg.id,&value,write,true);
		if(error)return error;
		if(write)return virt_vcpu_set_state(cpu->core,&state,sizeof(state));
		return mm_copy_to_user(mm,reg.addr,&value,sizeof(value))?EFAULT:0;
	}
	size_t size;
	void*location=reg_address(cpu,&state,reg.id,&size);
	if(!location)return (reg.id&KVM_REG_ARM_COPROC_MASK)==KVM_REG_ARM_CORE?EINVAL:ENOENT;
	if(write){
		uint8_t value[16];
		if(mm_copy_from_user(mm,value,reg.addr,size))return EFAULT;
		if(reg.id==ARM64_SYS_REG(3,0,0,0,5)){
			uint64_t mpidr;
			memcpy(&mpidr,value,sizeof(mpidr));
			return kvm_mpidr_write(cpu,&state,mpidr);
		}
		uint64_t compat[ARRAY_SIZE(cpu->compat_spsr)];
		memcpy(compat,cpu->compat_spsr,sizeof(compat));
		memcpy(location,value,size);
		error=virt_vcpu_set_state(cpu->core,&state,sizeof(state));
		if(error)memcpy(cpu->compat_spsr,compat,sizeof(compat));
		return error;
	}
	return mm_copy_to_user(mm,reg.addr,location,size)?EFAULT:0;
}

int kvm_reg_list(kvm_cpu*cpu,mm_struct*mm,uint64_t address){
	uint64_t count;
	if(mm_copy_from_user(mm,&count,address,sizeof(count)))return EFAULT;
	uint64_t needed=KVM_REG_COUNT+kvm_model_reg_count(cpu->owner);
	if(mm_copy_to_user(mm,address,&needed,sizeof(needed)))return EFAULT;
	if(count<needed)return E2BIG;
	for(unsigned index=0;index<needed;index++){
		uint64_t id=index<KVM_REG_COUNT?reg_id(index):kvm_model_reg_id(cpu->owner,index-KVM_REG_COUNT);
		if(address>UINTN_MAX-sizeof(count)-index*sizeof(id))return EFAULT;
		if(mm_copy_to_user(mm,address+sizeof(count)+index*sizeof(id),&id,sizeof(id)))return EFAULT;
	}
	return 0;
}

void kvm_initial_state(kvm_cpu*cpu,arm64_native_state*state){
	cpu->debug=(arm64_guest_debug){0};
	memzero(state,sizeof(*state));
	state->pstate=ARM64_NATIVE_PSTATE_EL1H|0x3c0;
	state->sys[NATIVE_SCTLR]=UINT64_C(0x30d00800);
	state->sys[NATIVE_MPIDR]=cpu->mpidr;
}

int kvm_cpu_init(kvm_cpu*cpu,mm_struct*mm,uint64_t address){
	struct kvm_vcpu_init init;
	if(mm_copy_from_user(mm,&init,address,sizeof(init)))return EFAULT;
	if(init.target!=KVM_ARM_TARGET_GENERIC_V8)return EINVAL;
	uint32_t supported=(1U<<KVM_ARM_VCPU_POWER_OFF)|(1U<<KVM_ARM_VCPU_PSCI_0_2);
	if(init.features[0]&~supported)return ENOENT;
	for(unsigned index=1;index<ARRAY_SIZE(init.features);index++)if(init.features[index])return ENOENT;
	if(cpu->initialized&&cpu->features!=init.features[0])return EINVAL;
	arm64_native_state state;
	kvm_initial_state(cpu,&state);
	int result=virt_vcpu_set_state(cpu->core,&state,sizeof(state));
	if(!result){
		kvm_power_init(cpu,init.features[0]);
		cpu->pending=(kvm_pending_mmio){0};
		memzero(cpu->compat_spsr,sizeof(cpu->compat_spsr));
	}
	return result;
}

int kvm_sysreg_exit(kvm_cpu*cpu,arm64_native_state*state,uint64_t esr){
	/* ESR SYS64 ISS uses its own field order, not the KVM one-reg encoding. */
	unsigned op0=(esr>>20)&3,op1=(esr>>14)&7,crn=(esr>>10)&15,crm=(esr>>1)&15,op2=(esr>>17)&7;
	uint64_t id=ARM64_SYS_REG(op0,op1,crn,crm,op2);
	unsigned reg=(esr>>5)&31;
	uint64_t operand=reg==31?0:state->x[reg];
	int model=arm64_guest_debug_access(&cpu->debug,(uint16_t)id,&operand,!(esr&1),false);
	if(model==ENOENT)model=arm64_guest_cpu_access(cpu->owner->model,state,(uint16_t)id,&operand,!(esr&1));
	if(model!=ENOENT){
		if(model)return model;
		if((esr&1)&&reg!=31)state->x[reg]=operand;
		state->pc+=4;
		return 0;
	}
	if(cpu->owner->vgic&&arm_vgic_has_sysreg((uint16_t)id,false)){
		int result=arm_vgic_sysreg(cpu->owner->vgic,cpu->id,(uint16_t)id,&operand,!(esr&1),false);
		if(result)return result;
		if((esr&1)&&reg!=31)state->x[reg]=operand;
		state->pc+=4;
		return 0;
	}
	int timer=kvm_timer_access(cpu,state,id,&operand,!(esr&1),false);
	if(timer!=ENOENT){
		if(timer)return timer;
		if((esr&1)&&reg!=31)state->x[reg]=operand;
		state->pc+=4;
		return 0;
	}
	for(unsigned index=0;index<ARRAY_SIZE(sysregs);index++){
		uint64_t hardware=sysregs[index].id;
		if(hardware!=id)continue;
		uint64_t*value=&state->sys[sysregs[index].bank];
		if(esr&1){
			if(reg!=31)state->x[reg]=*value;
		}else *value=reg==31?0:state->x[reg];
		state->pc+=4;
		return 0;
	}
	return ENOTSUP;
}
