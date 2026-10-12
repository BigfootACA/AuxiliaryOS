/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<arch/arm64/emulated-cpu.h>
#include<errno.h>
#include<string.h>

void arm64_emulated_cpu_init(arm64_emulated_cpu*cpu){
	if(!cpu)return;
	memset(cpu,0,sizeof(*cpu));
	cpu->registers[ARM64_EMULATED_SPSEL]=1;
	cpu->registers[ARM64_EMULATED_CPACR]=ARM64_EMULATED_CPACR_FP_ENABLE;
}

static void select_stack(arm64_emulated_cpu*cpu,cpu_context_aarch64*frame,uint64_t selected){
	selected&=1;
	if(selected==cpu->registers[ARM64_EMULATED_SPSEL])return;
	if(cpu->registers[ARM64_EMULATED_SPSEL]){
		cpu->sp_el1=frame->sp;
		frame->sp=cpu->registers[ARM64_EMULATED_SP_EL0];
	}else{
		cpu->registers[ARM64_EMULATED_SP_EL0]=frame->sp;
		frame->sp=cpu->sp_el1;
	}
	cpu->registers[ARM64_EMULATED_SPSEL]=selected;
}

int arm64_emulated_register_read(
	const arm64_emulated_cpu*cpu,const cpu_context_aarch64*frame,
	arm64_emulated_register reg,uint64_t*value
){
	if(!cpu||!frame||!value||(unsigned)reg>=ARM64_EMULATED_REGISTER_COUNT)return EINVAL;
	if(reg==ARM64_EMULATED_SP_EL0&&!cpu->registers[ARM64_EMULATED_SPSEL])*value=frame->sp;
	else *value=cpu->registers[reg];
	return 0;
}

int arm64_emulated_register_write(
	arm64_emulated_cpu*cpu,cpu_context_aarch64*frame,
	arm64_emulated_register reg,uint64_t value
){
	if(!cpu||!frame||(unsigned)reg>=ARM64_EMULATED_REGISTER_COUNT)return EINVAL;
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
	cpu->registers[reg]=value;
	return 0;
}
