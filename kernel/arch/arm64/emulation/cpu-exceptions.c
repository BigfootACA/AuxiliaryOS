/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<arch/arm64/emulated-cpu.h>
#include<errno.h>
#include<reference/esr.h>

bool arm64_emulated_exception_only(const arm64_emulated_cpu*cpu,arm64_emulated_exception_kind kind){
	if(!cpu||!arm64_emulated_cpu_mode(cpu)||(unsigned)kind>=ARM64_EMULATED_EXCEPTION_KIND_COUNT)return false;
	if(cpu->exception_depth>ARM64_EMULATED_EXCEPTION_LIMIT)return false;
	for(unsigned index=0;index<cpu->exception_depth;index++)if(cpu->exception_kinds[index]!=kind)return false;
	return true;
}

int arm64_emulated_exception_vector(const arm64_emulated_cpu*cpu,uint64_t*vector){
	if(!cpu)return EINVAL;
	return arm64_emulated_exception_vector_level(cpu,cpu->level,vector);
}

int arm64_emulated_exception_vector_level(const arm64_emulated_cpu*cpu,arm64_emulated_level level,uint64_t*vector){
	if(!cpu||!vector)return EINVAL;
	if(!arm64_emulated_cpu_mode(cpu)||(level!=ARM64_EMULATED_LEVEL_EL1&&level!=ARM64_EMULATED_LEVEL_EL2))return EINVAL;
	if(level>cpu->highest_level)return ENOTSUP;
	if(level<cpu->level)return EINVAL;
	uint64_t base=level==ARM64_EMULATED_LEVEL_EL2?cpu->el2_registers[ARM64_EMULATED_VBAR]:cpu->registers[ARM64_EMULATED_VBAR];
	uint64_t offset=0;
	if(level>cpu->level)offset=ARM64_EMULATED_LOWER_A64_SYNC;
	else if(cpu->registers[ARM64_EMULATED_SPSEL])offset=ARM64_EMULATED_SPX_SYNC;
	if(!base||(base&(ARM64_EMULATED_VECTOR_ALIGNMENT-1))||base>UINT64_MAX-offset)return EFAULT;
	*vector=base+offset;
	return 0;
}

static int select_mode(arm64_emulated_cpu*cpu,cpu_context_aarch64*frame,arm64_emulated_level level,unsigned stack){
	/* Temporarily select the shared SP_EL0 in the saved frame only. This
	 * parks the old EL's live SP before loading the destination stack bank. */
	int error=arm64_emulated_register_write(cpu,frame,ARM64_EMULATED_SPSEL,0);
	if(error)return error;
	cpu->level=level;
	return arm64_emulated_register_write(cpu,frame,ARM64_EMULATED_SPSEL,stack);
}

int arm64_emulated_exception_enter(arm64_emulated_cpu*cpu,cpu_context_aarch64*frame,uint64_t syndrome,uint64_t address){
	if(!cpu)return EINVAL;
	return arm64_emulated_exception_enter_level(cpu,frame,cpu->level,syndrome,address);
}

int arm64_emulated_exception_enter_level(
	arm64_emulated_cpu*cpu,cpu_context_aarch64*frame,
	arm64_emulated_level level,uint64_t syndrome,uint64_t address
){
	if(!cpu||!frame)return EINVAL;
	uint64_t vector;
	int error=arm64_emulated_exception_vector_level(cpu,level,&vector);
	if(error)return error;
	if(cpu->exception_depth>=ARM64_EMULATED_EXCEPTION_LIMIT)return ELOOP;
	bool repeated=cpu->repeated_faults&&cpu->fault_level==cpu->level&&cpu->fault_pc==frame->elr&&
		cpu->fault_address==address&&cpu->fault_syndrome==syndrome;
	unsigned count=repeated?cpu->repeated_faults+1:1;
	if(count>ARM64_EMULATED_REPEAT_LIMIT)return ELOOP;
	uint64_t saved=(frame->spsr&ARM64_EMULATED_NZCV_MASK)|cpu->registers[ARM64_EMULATED_DAIF]|arm64_emulated_cpu_mode(cpu);
	cpu->fault_pc=frame->elr;
	cpu->fault_address=address;
	cpu->fault_syndrome=syndrome;
	cpu->fault_level=cpu->level;
	cpu->repeated_faults=count;
	error=select_mode(cpu,frame,level,1);
	if(error)return error;
	uint64_t*registers=level==ARM64_EMULATED_LEVEL_EL2?cpu->el2_registers:cpu->registers;
	registers[ARM64_EMULATED_ELR]=frame->elr;
	registers[ARM64_EMULATED_SPSR]=saved;
	registers[ARM64_EMULATED_ESR]=syndrome;
	registers[ARM64_EMULATED_FAR]=address;
	cpu->registers[ARM64_EMULATED_DAIF]=ARM64_EMULATED_DAIF_MASK;
	arm64_emulated_exception_kind kind=ARM64_EMULATED_EXCEPTION_FAULT;
	if(level==ARM64_EMULATED_LEVEL_EL2&&((syndrome>>26)&63U)==ESR_EC_HVC_AARCH64)kind=ARM64_EMULATED_EXCEPTION_HYPERCALL;
	cpu->exception_kinds[cpu->exception_depth++]=kind;
	frame->elr=vector;
	return 0;
}

int arm64_emulated_exception_return(arm64_emulated_cpu*cpu,cpu_context_aarch64*frame){
	if(!cpu||!frame)return EINVAL;
	if(cpu->exception_depth>ARM64_EMULATED_EXCEPTION_LIMIT)return EINVAL;
	if(!arm64_emulated_cpu_mode(cpu))return EINVAL;
	const uint64_t*registers=cpu->level==ARM64_EMULATED_LEVEL_EL2?cpu->el2_registers:cpu->registers;
	uint64_t saved=registers[ARM64_EMULATED_SPSR],address=registers[ARM64_EMULATED_ELR];
	if(saved&ARM64_EMULATED_AARCH32)return ENOTSUP;
	unsigned mode=(unsigned)(saved&ARM64_EMULATED_MODE_MASK);
	arm64_emulated_level level;
	if(mode==ARM64_EMULATED_EL1T||mode==ARM64_EMULATED_EL1H)level=ARM64_EMULATED_LEVEL_EL1;
	else if(mode==ARM64_EMULATED_EL2T||mode==ARM64_EMULATED_EL2H)level=ARM64_EMULATED_LEVEL_EL2;
	else return ENOTSUP;
	if(level>cpu->level)return ENOTSUP;
	/* DDI0487M.c D24.2 HCR_EL2.TGE makes any return to EL1 illegal. */
	if(level==ARM64_EMULATED_LEVEL_EL1&&(cpu->hcr&ARM64_EMULATED_HCR_TGE))return ENOTSUP;
	int error=select_mode(cpu,frame,level,mode&1);
	if(error)return error;
	cpu->registers[ARM64_EMULATED_DAIF]=saved&ARM64_EMULATED_DAIF_MASK;
	frame->spsr=(frame->spsr&~ARM64_EMULATED_NZCV_MASK)|(saved&ARM64_EMULATED_NZCV_MASK);
	frame->elr=address;
	if(cpu->exception_depth)cpu->exception_kinds[--cpu->exception_depth]=ARM64_EMULATED_EXCEPTION_FAULT;
	return 0;
}
