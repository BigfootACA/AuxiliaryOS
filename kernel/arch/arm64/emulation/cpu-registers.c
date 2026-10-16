/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<arch/arm64/emulated-cpu.h>
#include<errno.h>
#include<string.h>

void arm64_emulated_cpu_init(arm64_emulated_cpu*cpu){
	(void)arm64_emulated_cpu_init_level(cpu,ARM64_EMULATED_LEVEL_EL1);
}

int arm64_emulated_cpu_init_level(arm64_emulated_cpu*cpu,arm64_emulated_level level){
	if(!cpu||(level!=ARM64_EMULATED_LEVEL_EL1&&level!=ARM64_EMULATED_LEVEL_EL2))return EINVAL;
	memset(cpu,0,sizeof(*cpu));
	cpu->level=cpu->highest_level=level;
	if(level==ARM64_EMULATED_LEVEL_EL2)cpu->hcr=ARM64_EMULATED_HCR_RW;
	cpu->registers[ARM64_EMULATED_SPSEL]=1;
	cpu->registers[ARM64_EMULATED_CPACR]=ARM64_EMULATED_CPACR_FP_ENABLE;
	return 0;
}

int arm64_emulated_hcr_write(arm64_emulated_cpu*cpu,uint64_t value){
	if(!cpu||!arm64_emulated_cpu_mode(cpu))return EINVAL;
	if(cpu->level!=ARM64_EMULATED_LEVEL_EL2)return EPERM;
	/* AArch32 EL1 is not advertised. Only ordinary EL2 general-exception
	 * routing is implemented; Stage2, VHE and other trap controls are rejected. */
	value|=ARM64_EMULATED_HCR_RW;
	if(value&~(ARM64_EMULATED_HCR_RW|ARM64_EMULATED_HCR_TGE))return ENOTSUP;
	cpu->hcr=value;
	return 0;
}

arm64_emulated_mode arm64_emulated_cpu_mode(const arm64_emulated_cpu*cpu){
	if(!cpu||cpu->level<ARM64_EMULATED_LEVEL_EL1||cpu->level>cpu->highest_level)return ARM64_EMULATED_MODE_INVALID;
	if(cpu->highest_level>ARM64_EMULATED_LEVEL_EL2||cpu->registers[ARM64_EMULATED_SPSEL]>1)return ARM64_EMULATED_MODE_INVALID;
	bool stack=cpu->registers[ARM64_EMULATED_SPSEL]!=0;
	if(cpu->level==ARM64_EMULATED_LEVEL_EL2)return stack?ARM64_EMULATED_EL2H:ARM64_EMULATED_EL2T;
	return stack?ARM64_EMULATED_EL1H:ARM64_EMULATED_EL1T;
}

static int bank_access(const arm64_emulated_cpu*cpu,arm64_emulated_level level){
	if(!arm64_emulated_cpu_mode(cpu)||(level!=ARM64_EMULATED_LEVEL_EL1&&level!=ARM64_EMULATED_LEVEL_EL2))return EINVAL;
	if(level>cpu->highest_level)return ENOTSUP;
	if(level>cpu->level)return EPERM;
	return 0;
}

static void select_stack(arm64_emulated_cpu*cpu,cpu_context_aarch64*frame,uint64_t selected){
	selected&=1;
	if(selected==cpu->registers[ARM64_EMULATED_SPSEL])return;
	uint64_t*stack=cpu->level==ARM64_EMULATED_LEVEL_EL2?&cpu->sp_el2:&cpu->sp_el1;
	if(cpu->registers[ARM64_EMULATED_SPSEL]){
		*stack=frame->sp;
		frame->sp=cpu->registers[ARM64_EMULATED_SP_EL0];
	}else{
		cpu->registers[ARM64_EMULATED_SP_EL0]=frame->sp;
		frame->sp=*stack;
	}
	cpu->registers[ARM64_EMULATED_SPSEL]=selected;
}

int arm64_emulated_register_read(
	const arm64_emulated_cpu*cpu,const cpu_context_aarch64*frame,
	arm64_emulated_register reg,uint64_t*value
){
	return arm64_emulated_register_read_level(cpu,frame,ARM64_EMULATED_LEVEL_EL1,reg,value);
}

int arm64_emulated_register_read_level(
	const arm64_emulated_cpu*cpu,const cpu_context_aarch64*frame,
	arm64_emulated_level level,arm64_emulated_register reg,uint64_t*value
){
	if(!cpu||!frame||!value||(unsigned)reg>=ARM64_EMULATED_REGISTER_COUNT)return EINVAL;
	int error=bank_access(cpu,level);
	if(error)return error;
	if(level==ARM64_EMULATED_LEVEL_EL2){
		if(reg<ARM64_EMULATED_BANKED_REGISTER_COUNT){
			*value=cpu->el2_registers[reg];
			return 0;
		}
		if(reg==ARM64_EMULATED_CPACR||reg==ARM64_EMULATED_PAR)return ENOTSUP;
	}
	if(reg==ARM64_EMULATED_SP_EL0&&!cpu->registers[ARM64_EMULATED_SPSEL])*value=frame->sp;
	else *value=cpu->registers[reg];
	return 0;
}

int arm64_emulated_register_write(
	arm64_emulated_cpu*cpu,cpu_context_aarch64*frame,
	arm64_emulated_register reg,uint64_t value
){
	return arm64_emulated_register_write_level(cpu,frame,ARM64_EMULATED_LEVEL_EL1,reg,value);
}

int arm64_emulated_register_write_level(
	arm64_emulated_cpu*cpu,cpu_context_aarch64*frame,
	arm64_emulated_level level,arm64_emulated_register reg,uint64_t value
){
	if(!cpu||!frame||(unsigned)reg>=ARM64_EMULATED_REGISTER_COUNT)return EINVAL;
	int error=bank_access(cpu,level);
	if(error)return error;
	if(level==ARM64_EMULATED_LEVEL_EL2&&(reg==ARM64_EMULATED_CPACR||reg==ARM64_EMULATED_PAR))return ENOTSUP;
	if(reg==ARM64_EMULATED_CPACR&&value!=ARM64_EMULATED_CPACR_FP_ENABLE)return ENOTSUP;
	switch(reg){
		case ARM64_EMULATED_SPSEL:select_stack(cpu,frame,value);return 0;
		case ARM64_EMULATED_SP_EL0:
			if(!cpu->registers[ARM64_EMULATED_SPSEL])frame->sp=value;
			break;
		case ARM64_EMULATED_VBAR:value&=~(ARM64_EMULATED_VECTOR_ALIGNMENT-1);break;
		case ARM64_EMULATED_DAIF:value&=ARM64_EMULATED_DAIF_MASK;break;
		default:break;
	}
	if(level==ARM64_EMULATED_LEVEL_EL2&&reg<ARM64_EMULATED_BANKED_REGISTER_COUNT)cpu->el2_registers[reg]=value;
	else cpu->registers[reg]=value;
	return 0;
}

int arm64_emulated_stack_read(const arm64_emulated_cpu*cpu,const cpu_context_aarch64*frame,arm64_emulated_level level,uint64_t*value){
	if(!cpu||!frame||!value)return EINVAL;
	int error=bank_access(cpu,level);
	if(error)return error;
	if(level==cpu->level&&cpu->registers[ARM64_EMULATED_SPSEL])*value=frame->sp;
	else *value=level==ARM64_EMULATED_LEVEL_EL2?cpu->sp_el2:cpu->sp_el1;
	return 0;
}

int arm64_emulated_stack_write(arm64_emulated_cpu*cpu,cpu_context_aarch64*frame,arm64_emulated_level level,uint64_t value){
	if(!cpu||!frame)return EINVAL;
	int error=bank_access(cpu,level);
	if(error)return error;
	if(level==ARM64_EMULATED_LEVEL_EL2)cpu->sp_el2=value;
	else cpu->sp_el1=value;
	if(level==cpu->level&&cpu->registers[ARM64_EMULATED_SPSEL])frame->sp=value;
	return 0;
}
