/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"guest-machine-private.h"
#include<platform.h>

#define REG(_op0,_op1,_crn,_crm,_op2) ARM64_CPU_SYSREG(_op0,_op1,_crn,_crm,_op2)

static int timer_register(arm64_native_state*state,uint16_t reg,uint64_t*value,bool write){
	unsigned kind,offset;
	switch(reg){
		case REG(3,3,14,0,0):if(!write)*value=virt_guest_counter_hz();return 0;
		case REG(3,3,14,0,1):if(write)return ENOTSUP;*value=virt_guest_counter()-state->cntpoff;return 0;
		case REG(3,3,14,0,2):if(write)return ENOTSUP;*value=virt_guest_counter()-state->cntvoff;return 0;
		case REG(3,3,14,0,5):if(write)return ENOTSUP;*value=virt_guest_counter()-state->cntpoff;return 0;
		case REG(3,3,14,0,6):if(write)return ENOTSUP;*value=virt_guest_counter()-state->cntvoff;return 0;
		case REG(3,3,14,2,0):case REG(3,3,14,2,1):case REG(3,3,14,2,2):kind=0;break;
		case REG(3,3,14,3,0):case REG(3,3,14,3,1):case REG(3,3,14,3,2):kind=1;break;
		default:return ENOENT;
	}
	offset=reg&7;
	uint64_t*control=&state->sys[kind?NATIVE_CNTV_CTL:NATIVE_CNTP_CTL];
	uint64_t*compare=&state->sys[kind?NATIVE_CNTV_CVAL:NATIVE_CNTP_CVAL];
	uint64_t now=virt_guest_counter()-(kind?state->cntvoff:state->cntpoff);
	if(write){
		if(offset==1)*control=*value&3;
		else *compare=offset==2?*value:now+(int32_t)*value;
	}else if(offset==1)*value=(*control&3)|((*control&1)&&now>=*compare?4:0);
	else *value=offset==2?*compare:(uint32_t)(*compare-now);
	return 0;
}

static bool timer_group_register(uint16_t reg){
	return ((reg>>14)&3)==3&&((reg>>11)&7)==3&&((reg>>7)&15)==14&&((reg>>3)&15)<8;
}

int arm64_guest_pmu_access(
	arm64_emulated_pmu*pmu,arm64_native_state*state,uint16_t reg,unsigned rt,bool write
){
	arm64_emulated_pmu_register target;
	if(!arm64_emulated_pmu_is_register(reg))return ENOENT;
	if(!pmu->available)return arm64_guest_machine_undefined(state);
	if(!arm64_emulated_pmu_decode(reg,&target))return arm64_guest_machine_undefined(state);
	bool user=(state->pstate&15)==ARM64_NATIVE_PSTATE_EL0;
	uint64_t value=rt==31?0:state->x[rt];
	if(user){
		bool permitted;
		switch(target){
			case ARM64_EMULATED_PMUSERENR:permitted=!write;break;
			case ARM64_EMULATED_PMCCNTR:
				permitted=(pmu->user_access&
					(ARM64_EMULATED_PMU_USERENR_EN|ARM64_EMULATED_PMU_USERENR_CR))==
					(ARM64_EMULATED_PMU_USERENR_EN|ARM64_EMULATED_PMU_USERENR_CR);break;
			case ARM64_EMULATED_PMXEVCNTR:
			case ARM64_EMULATED_PMSELR:
				permitted=(pmu->user_access&
					(ARM64_EMULATED_PMU_USERENR_EN|ARM64_EMULATED_PMU_USERENR_ER))==
					(ARM64_EMULATED_PMU_USERENR_EN|ARM64_EMULATED_PMU_USERENR_ER);break;
			case ARM64_EMULATED_PMINTENSET:case ARM64_EMULATED_PMINTENCLR:permitted=false;break;
			default:permitted=!!(pmu->user_access&ARM64_EMULATED_PMU_USERENR_EN);break;
		}
		if(!permitted)return arm64_guest_machine_undefined(state);
	}
	if((target==ARM64_EMULATED_PMXEVCNTR||target==ARM64_EMULATED_PMXEVTYPER)&&pmu->selected!=31)
		return arm64_guest_machine_undefined(state);
	uint64_t now=arm_read_cntvct();
	int error=arm64_emulated_pmu_set_level(pmu,now,user?ARM64_EMULATED_PMU_EL0:ARM64_EMULATED_PMU_EL1);
	if(error)return arm64_guest_machine_undefined(state);
	error=write?arm64_emulated_pmu_write(pmu,target,now,value):arm64_emulated_pmu_read(pmu,target,now,&value);
	if(error)return arm64_guest_machine_undefined(state);
	if(!write&&rt!=31)state->x[rt]=value;
	state->pc+=4;
	return 0;
}

int arm64_guest_machine_timer(arm64_guest_machine*machine,arm64_native_state*state){
	for(unsigned kind=0;kind<2;kind++){
		uint64_t ctl=state->sys[kind?NATIVE_CNTV_CTL:NATIVE_CNTP_CTL];
		uint64_t now=virt_guest_counter()-(kind?state->cntvoff:state->cntpoff);
		uint64_t compare=state->sys[kind?NATIVE_CNTV_CVAL:NATIVE_CNTP_CVAL];
		unsigned irq=kind?machine->layout.virtual_timer_irq:machine->layout.physical_timer_irq;
		int error=arm_vgic_set_level(machine->gic,0,irq,(ctl&3)==1&&now>=compare);
		if(error)return error;
	}
	return 0;
}

static int debug_register(arm64_guest_machine*machine,uint16_t reg,uint64_t*value,bool write){
	arm64_native_debug*bank=&machine->debug_bank;
	if(bank->id&&(reg&REG(3,7,15,0,4))==REG(2,0,0,0,4)){
		unsigned index=(reg>>3)&15,kind=reg&3;
		bool watch=kind>=2;
		unsigned shift=watch?ARM64_DEBUG_WRP_SHIFT:ARM64_DEBUG_BRP_SHIFT;
		if(index>((bank->id>>shift)&15))return ENOTSUP;
		arm64_debug_comparator*slot=watch?&bank->watchpoints[index]:&bank->breakpoints[index];
		uint64_t mask=watch?ARM64_DEBUG_WCR_MASK:ARM64_DEBUG_BCR_MASK;
		if(kind&1){
			if(write)slot->control=*value&mask;
			else *value=slot->control;
		}else if(write)slot->address=*value&~UINT64_C(3);
		else *value=slot->address;
	}else{
		if(bank->id&&write&&reg==GUEST_MDSCR)*value&=ARM64_DEBUG_MDSCR_MASK|(UINT64_C(1)<<12);
		int error=arm64_guest_debug_access(&machine->debug,reg,value,write,false);
		if(error||!bank->id||(reg!=GUEST_MDSCR&&reg!=GUEST_OSLAR))return error;
	}
	if(!write)return 0;
	bank->mdscr=machine->debug.os_lock?0:machine->debug.mdscr&ARM64_DEBUG_MDSCR_MASK;
	return virt_vcpu_set_state_group(machine->cpu,VIRT_STATE_GROUP_ARM64_DEBUG,bank,sizeof(*bank));
}

int arm64_guest_machine_sysreg(arm64_guest_machine*machine,arm64_native_state*state,uint64_t esr){
	unsigned op0=(esr>>20)&3,op1=(esr>>14)&7,crn=(esr>>10)&15,crm=(esr>>1)&15,op2=(esr>>17)&7;
	uint16_t reg=REG(op0,op1,crn,crm,op2);
	unsigned rt=(esr>>5)&31;
	bool write=!(esr&1);
	uint64_t value=rt==31?0:state->x[rt];
	int pmu=arm64_guest_pmu_access(&machine->pmu,state,reg,rt,write);
	if(pmu!=ENOENT)return pmu;
	int error=debug_register(machine,reg,&value,write);
	if(error==ENOENT)error=arm64_guest_cpu_access(machine->model,state,reg,&value,write);
	if(error==ENOENT)error=timer_register(state,reg,&value,write);
	if((error==ENOENT||error==ENOTSUP)&&timer_group_register(reg))
		return arm64_guest_machine_undefined(state);
	if(error==ENOENT){
		arm64_native_sysreg bank;
		switch(reg){
			case REG(3,0,1,0,1):bank=NATIVE_ACTLR;break;
			case REG(3,0,1,0,2):bank=NATIVE_CPACR;break;
			case REG(3,0,13,0,1):bank=NATIVE_CONTEXTIDR;break;
			case REG(3,2,0,0,0):bank=NATIVE_CSSELR;break;
			case REG(3,0,10,2,0):bank=NATIVE_MAIR;break;
			case REG(3,0,10,3,0):bank=NATIVE_AMAIR;break;
			case REG(3,0,12,0,0):bank=NATIVE_VBAR;break;
			case REG(3,0,4,0,1):bank=NATIVE_ELR;break;
			case REG(3,0,4,0,0):bank=NATIVE_SPSR;break;
			case REG(3,0,5,2,0):bank=NATIVE_ESR;break;
			case REG(3,0,6,0,0):bank=NATIVE_FAR;break;
			case REG(3,0,7,4,0):bank=NATIVE_PAR;break;
			case REG(3,0,5,1,0):bank=NATIVE_AFSR0;break;
			case REG(3,0,5,1,1):bank=NATIVE_AFSR1;break;
			case REG(3,3,13,0,2):bank=NATIVE_TPIDR0;break;
			case REG(3,3,13,0,3):bank=NATIVE_TPIDRRO;break;
			case REG(3,0,13,0,4):bank=NATIVE_TPIDR1;break;
			case REG(3,0,14,1,0):bank=NATIVE_CNTKCTL;break;
			case REG(3,0,2,0,0):bank=NATIVE_TTBR0;break;
			case REG(3,0,2,0,1):bank=NATIVE_TTBR1;break;
			case REG(3,0,2,0,2):bank=NATIVE_TCR;break;
			case REG(3,0,1,0,0):bank=NATIVE_SCTLR;break;
			case REG(3,0,0,0,5):
				if(write)return EACCES;
				value=state->sys[NATIVE_MPIDR];
				goto complete;
			default:return ENOTSUP;
		}
		if(write)state->sys[bank]=value;
		else value=state->sys[bank];
		error=0;
	}
	if(error)return error;
complete:
	if(!write&&rt!=31)state->x[rt]=value;
	state->pc+=4;
	return 0;
}
