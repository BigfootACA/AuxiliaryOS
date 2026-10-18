/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"handoff-private.h"
#include<arch/arm64/hyp.h>
#include<kernel/mm/arm64-stage1.h>

#define EL1_TCR_EPD0 (UINT64_C(1)<<7)
#define EL1_TCR_EPD1 (UINT64_C(1)<<23)
#define EL1_TCR_LOWER_CONTROL UINT64_C(0xff3f)
#define EL1_TCR_IPS_SHIFT 32U
#define EL1_TCR_TBI0_SHIFT 37U
#define EL2_TCR_PS_SHIFT 16U
#define EL2_TCR_TBI_SHIFT 20U
#define EL1_TCR_BASE_MASK UINT64_C(0x7700000000)
#define EL1_SCTLR_SHARED (UINT64_C(0x100f)|(UINT64_C(1)<<19))
#define EL1_SCTLR_EE (UINT64_C(1)<<25)
#define EL2_TABLE_ENTRY_BUDGET (1U<<20)
#define TABLE_VALID UINT64_C(1)
#define TABLE_NEXT UINT64_C(2)
#define TABLE_PXN (UINT64_C(1)<<59)
#define TABLE_UXN (UINT64_C(1)<<60)
#define PAGE_PXN (UINT64_C(1)<<53)
#define PAGE_UXN (UINT64_C(1)<<54)
#define TABLE_ADDRESS (ARM64_STAGE1_PA_MASK&~(PAGE_SIZE-1))

bool kexec_arm64_owns_el2(void){
	if(arm_read_current_el().EL!=CURR_EL1)return false;
	hyp_info info;
	return !hyp_get_info(&info)&&(info.features&HYP_FEATURE_JUMP);
}

int kexec_arm64_preferred_level(kexec_execution_level*level){
	if(!level)return EINVAL;
	if(arm_read_current_el().EL!=CURR_EL1)return ENOTSUP;
	*level=KEXEC_LEVEL_EL1;
	if(kexec_arm64_owns_el2())*level=KEXEC_LEVEL_EL2;
	return 0;
}

int kexec_arm64_el2_format(const kexec_arm64_mmu*mmu,bool vhe,kexec_arm64_el2_registers*out){
	if(!mmu||!out)return EINVAL;
	kexec_arm64_el2_registers next={
		.hcr=KEXEC_ARM64_HCR_RW,
		.sctlr=KEXEC_ARM64_SCTLR_EL2_MMU_OFF,
		.tcr=KEXEC_ARM64_TCR_EL2_RES1|16,
		.mair=mmu->mair,
	};
	if(!mmu->apply){
		*out=next;
		return 0;
	}
	/* Both firmware and the retained physical control record are little endian. */
	if(mmu->sctlr&EL1_SCTLR_EE)return ENOTSUP;
	if(vhe){
		/* DDI0487M.c D24.2.194: E2H=1 provides the same two-range TCR
		 * layout and EL1-style descriptors, including upper loader mappings. */
		next.hcr|=KEXEC_ARM64_HCR_E2H|KEXEC_ARM64_HCR_TGE;
		next.sctlr=mmu->sctlr;
		next.tcr=mmu->tcr;
		next.ttbr0=mmu->ttbr0;
		next.ttbr1=mmu->ttbr1;
		next.vbar=mmu->vbar;
	}else{
		next.tcr=KEXEC_ARM64_TCR_EL2_RES1;
		uint64_t allowed=ARM64_STAGE1_SCTLR_RES1|ARM64_STAGE1_SCTLR_NO_AA32_EL0_RES1|EL1_SCTLR_SHARED;
		if(mmu->sctlr&~allowed)return ENOTSUP;
		next.sctlr|=mmu->sctlr&EL1_SCTLR_SHARED;
		next.ttbr0=mmu->ttbr0&(ARM64_STAGE1_PA_MASK|UINT64_C(1));
		if(mmu->sctlr&KEXEC_ARM64_SCTLR_MMU_ENABLE){
			if((mmu->tcr&EL1_TCR_EPD0)||((mmu->tcr>>14)&3))return ENOTSUP;
			unsigned size=mmu->tcr&63U;
			if(size<16||size>39)return ENOTSUP;
			if(mmu->ttbr1&&!(mmu->tcr&EL1_TCR_EPD1))return ENOTSUP;
			if(mmu->tcr&~(UINT64_C(0xffffffff)|EL1_TCR_BASE_MASK))return ENOTSUP;
			if(!next.ttbr0)return EINVAL;
		}
		next.tcr|=mmu->tcr&EL1_TCR_LOWER_CONTROL;
		next.tcr|=((mmu->tcr>>EL1_TCR_IPS_SHIFT)&7)<<EL2_TCR_PS_SHIFT;
		next.tcr|=((mmu->tcr>>EL1_TCR_TBI0_SHIFT)&1)<<EL2_TCR_TBI_SHIFT;
	}
	*out=next;
	return 0;
}

static int compatible_table(kexec_plan*plan,uint64_t physical,unsigned level,unsigned entries,size_t*budget){
	const uint64_t*table=kexec_plan_source(plan,physical,entries*sizeof(*table),KEXEC_MEMORY_READ);
	if(!table)return EFAULT;
	for(unsigned index=0;index<entries;index++){
		if(!*budget)return E2BIG;
		(*budget)--;
		uint64_t entry=__atomic_load_n(table+index,__ATOMIC_ACQUIRE);
		if(!(entry&TABLE_VALID))continue;
		if(level<3&&(entry&TABLE_NEXT)){
			/* Non-VHE EL2 uses XNTable where EL1 distinguishes privileged
			 * and unprivileged execution. Never silently change that policy. */
			if(!!(entry&TABLE_PXN)!=!!(entry&TABLE_UXN))return ENOTSUP;
			int error=compatible_table(plan,entry&TABLE_ADDRESS,level+1,PAGE_SIZE/sizeof(*table),budget);
			if(error)return error;
		}else{
			if(!level||(level==3&&!(entry&TABLE_NEXT)))return EINVAL;
			if(!!(entry&PAGE_PXN)!=!!(entry&PAGE_UXN))return ENOTSUP;
		}
	}
	return 0;
}

int kexec_arm64_el2_tables(kexec_plan*plan,const kexec_arm64_mmu*mmu){
	if(!plan||!mmu)return EINVAL;
	if(!mmu->apply||!(mmu->sctlr&KEXEC_ARM64_SCTLR_MMU_ENABLE))return 0;
	unsigned bits=64-(mmu->tcr&63U);
	if(bits<25||bits>48)return ENOTSUP;
	unsigned level=4-(bits-12+8)/9;
	unsigned entries=1U<<(bits-12-9*(3-level));
	uint64_t alignment=(uint64_t)entries*sizeof(uint64_t);
	/* The initial table can occupy an aligned fraction of a page. Preserve
	 * its meaningful subpage address and inspect only its active entries. */
	uint64_t root=mmu->ttbr0&ARM64_STAGE1_PA_MASK&~(alignment-1);
	size_t budget=EL2_TABLE_ENTRY_BUDGET;
	return compatible_table(plan,root,level,entries,&budget);
}

int kexec_arm64_el2_select(kexec_plan*plan,const kexec_arm64_mmu*mmu,bool vhe,kexec_arm64_el2_registers*out){
	if(!plan||!mmu||!out)return EINVAL;
	kexec_arm64_el2_registers next;
	/* Loaders configuring their EL1 bank at EL2 must not unexpectedly write
	 * the VHE host aliases. Prefer ordinary EL2 whenever its table semantics
	 * can represent the pending regime without changing access permissions. */
	int error=kexec_arm64_el2_format(mmu,false,&next);
	if(!error)error=kexec_arm64_el2_tables(plan,mmu);
	if(error==ENOTSUP&&vhe)error=kexec_arm64_el2_format(mmu,true,&next);
	if(error)return error;
	*out=next;
	return 0;
}
