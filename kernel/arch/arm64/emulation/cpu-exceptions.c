/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<arch/arm64/emulated-cpu.h>
#include<errno.h>

int arm64_emulated_exception_vector(const arm64_emulated_cpu*cpu,uint64_t*vector){
	if(!cpu||!vector)return EINVAL;
	uint64_t base=cpu->registers[ARM64_EMULATED_VBAR];
	uint64_t offset=cpu->registers[ARM64_EMULATED_SPSEL]?ARM64_EMULATED_SPX_SYNC:0;
	if(!base||(base&(ARM64_EMULATED_VECTOR_ALIGNMENT-1))||base>UINT64_MAX-offset)return EFAULT;
	*vector=base+offset;
	return 0;
}

int arm64_emulated_exception_enter(arm64_emulated_cpu*cpu,cpu_context_aarch64*frame,uint64_t syndrome,uint64_t address){
	if(!cpu||!frame)return EINVAL;
	uint64_t vector;
	int error=arm64_emulated_exception_vector(cpu,&vector);
	if(error)return error;
	if(cpu->exception_depth>=ARM64_EMULATED_EXCEPTION_LIMIT)return ELOOP;
	bool repeated=cpu->repeated_faults&&cpu->fault_pc==frame->elr&&cpu->fault_address==address&&cpu->fault_syndrome==syndrome;
	unsigned count=repeated?cpu->repeated_faults+1:1;
	if(count>ARM64_EMULATED_REPEAT_LIMIT)return ELOOP;
	cpu->fault_pc=frame->elr;
	cpu->fault_address=address;
	cpu->fault_syndrome=syndrome;
	cpu->repeated_faults=count;
	cpu->registers[ARM64_EMULATED_ELR]=frame->elr;
	cpu->registers[ARM64_EMULATED_SPSR]=(frame->spsr&ARM64_EMULATED_NZCV_MASK)|cpu->registers[ARM64_EMULATED_DAIF]|
		(cpu->registers[ARM64_EMULATED_SPSEL]?ARM64_EMULATED_EL1H:ARM64_EMULATED_EL1T);
	cpu->registers[ARM64_EMULATED_ESR]=syndrome;
	cpu->registers[ARM64_EMULATED_FAR]=address;
	error=arm64_emulated_register_write(cpu,frame,ARM64_EMULATED_SPSEL,1);
	if(error)return error;
	cpu->registers[ARM64_EMULATED_DAIF]=ARM64_EMULATED_DAIF_MASK;
	cpu->exception_depth++;
	frame->elr=vector;
	return 0;
}

int arm64_emulated_exception_return(arm64_emulated_cpu*cpu,cpu_context_aarch64*frame){
	if(!cpu||!frame)return EINVAL;
	uint64_t saved=cpu->registers[ARM64_EMULATED_SPSR];
	unsigned mode=(unsigned)(saved&ARM64_EMULATED_MODE_MASK);
	if(mode!=ARM64_EMULATED_EL1T&&mode!=ARM64_EMULATED_EL1H)return ENOTSUP;
	int error=arm64_emulated_register_write(cpu,frame,ARM64_EMULATED_SPSEL,mode&1);
	if(error)return error;
	cpu->registers[ARM64_EMULATED_DAIF]=saved&ARM64_EMULATED_DAIF_MASK;
	frame->spsr=(frame->spsr&~ARM64_EMULATED_NZCV_MASK)|(saved&ARM64_EMULATED_NZCV_MASK);
	frame->elr=cpu->registers[ARM64_EMULATED_ELR];
	if(cpu->exception_depth)cpu->exception_depth--;
	return 0;
}
