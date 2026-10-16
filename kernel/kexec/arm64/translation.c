/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"handoff-private.h"
#include<kernel/mm/arm64-stage1.h>

static int read_table(void*context,uint64_t address,void*data,size_t size){
	kexec_arm64_handoff*handoff=context;
	const void*source=kexec_plan_source(handoff->plan,address,size,KEXEC_MEMORY_READ);
	if(!source)return EFAULT;
	memcpy(data,source,size);
	return 0;
}

static int authorize(void*context,uint64_t address,size_t size,arm64_stage1_access access){
	kexec_arm64_handoff*handoff=context;
	uint32_t permissions=0;
	if(access&ARM64_STAGE1_READ)permissions|=KEXEC_MEMORY_READ;
	if(access&ARM64_STAGE1_WRITE)permissions|=KEXEC_MEMORY_WRITE;
	if(access&ARM64_STAGE1_EXECUTE)permissions|=KEXEC_MEMORY_EXECUTE;
	if(kexec_plan_covered(handoff->plan,address,size,permissions))return 0;
	/* The backend separately owns its control allocation; it was created
	 * after the plan's caller-owned ranges were sealed. It is never a source
	 * of guest page-table descriptors or write authorization. */
	uint64_t base=mm_pinned_phys(handoff->memory);
	size_t length=mm_pinned_size(handoff->memory);
	if((access&ARM64_STAGE1_WRITE)||address<base||address-base>=length||size>length-(address-base))return EFAULT;
	return 0;
}

static const arm64_stage1_physical_ops physical_ops={.read_authorized=read_table,.authorize=authorize};

static int check_address(
	kexec_arm64_handoff*handoff,const arm64_stage1_state*state,
	uint64_t address,uint64_t expected,size_t size,arm64_stage1_access access
){
	arm64_stage1_context context={
		.level=state->regime==ARM64_STAGE1_REGIME_EL2?ARM64_STAGE1_EL2:ARM64_STAGE1_EL1,
	};
	arm64_stage1_translation result;
	int error=arm64_stage1_translate(state,&physical_ops,handoff,address,size,access,&context,&result);
	if(error)return error;
	if(result.physical!=expected||result.span<size)return EFAULT;
	return 0;
}

int kexec_arm64_el2_validate(kexec_arm64_handoff*handoff,const kexec_arm64_mmu*mmu,const kexec_arm64_el2_registers*el2){
	if(!handoff||!handoff->plan||!handoff->memory||!mmu||!el2)return EINVAL;
	if(!mmu->apply||!(el2->sctlr&KEXEC_ARM64_SCTLR_MMU_ENABLE))return 0;
	arm64_stage1_state state;
	arm64_stage1_init(&state);
	if(!(el2->hcr&KEXEC_ARM64_HCR_E2H))state.regime=ARM64_STAGE1_REGIME_EL2;
	int error=arm64_stage1_register_write(&state,ARM64_STAGE1_SCTLR,el2->sctlr);
	if(!error)error=arm64_stage1_register_write(&state,ARM64_STAGE1_TCR,el2->tcr);
	if(error)return error;
	state.registers[ARM64_STAGE1_TTBR0]=el2->ttbr0;
	state.registers[ARM64_STAGE1_TTBR1]=mmu->ttbr1;
	state.registers[ARM64_STAGE1_MAIR]=mmu->mair;
	const kexec_target*target=kexec_plan_target(handoff->plan);
	uint64_t pc=target->translated?target->physical_pc:target->pc;
	uint64_t sp=target->translated?target->physical_sp:target->sp;
	error=check_address(handoff,&state,target->pc,pc,4,ARM64_STAGE1_READ|ARM64_STAGE1_EXECUTE);
	if(!error&&target->kind==KEXEC_ENTRY_ARM64_CONTINUATION){
		if(!target->sp||!sp)return EFAULT;
		error=check_address(handoff,&state,target->sp-1,sp-1,1,ARM64_STAGE1_READ|ARM64_STAGE1_WRITE);
	}
	/* SCTLR.M becomes active before the final register loads/ERET. Validate
	 * both the instruction page and its adjacent read-only control record in
	 * the actual chosen EL2 regime, while rollback is still possible. */
	uint64_t base=mm_pinned_phys(handoff->memory);
	if(!error)error=check_address(handoff,&state,base,base,PAGE_SIZE,ARM64_STAGE1_READ|ARM64_STAGE1_EXECUTE);
	if(!error)error=check_address(handoff,&state,base+KEXEC_ARM64_DATA_OFFSET,base+KEXEC_ARM64_DATA_OFFSET,PAGE_SIZE,ARM64_STAGE1_READ);
	return error;
}
