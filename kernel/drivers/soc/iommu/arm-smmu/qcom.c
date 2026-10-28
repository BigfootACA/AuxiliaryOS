/* SPDX-License-Identifier: GPL-2.0-only */

#include"arm-smmu.h"

int smmu_qcom_limit_context_banks(arm_smmu_hw*hw){
	const arm_smmu_qcom_config*config;
	unsigned i;
	if(!hw)return EINVAL;
	if(!hw->profile||!hw->profile->qcom||!(config=hw->profile->config))return 0;
	if(config->context_count_count&&!config->context_counts)return EINVAL;
	for(i=0;i<config->context_count_count;i++){
		const arm_smmu_context_count*entry=&config->context_counts[i];
		if(hw->num_context_banks!=entry->reported)continue;
		if(!entry->usable||entry->usable>entry->reported)return EINVAL;
		hw->num_context_banks=entry->usable;
		if(hw->dev)dev_info(hw->dev,"using %u of %u reported context banks",
			entry->usable,entry->reported);
		break;
	}
	return 0;
}

static uint32_t client_actlr(arm_smmu_hw*hw,device*consumer){
	static const char*const clients[]={
		"qcom,adreno","qcom,adreno-gmu","qcom,adreno-smmu",
		"qcom,kgsl-3d0","qcom,gen8-gmu","qcom,adreno-gmu-830.1",
	};
	if(!consumer||!hw->profile||!hw->profile->qcom||!hw->profile->mmu500||
		hw->profile->sdm845)return 0;
	for(unsigned i=0;i<ARRAY_SIZE(clients);i++)if(of_is_compatible(&consumer->of,clients[i]))
		return SMMU_QCOM_ACTLR_PREFETCH_DEEP|SMMU_MMU500_ACTLR_CPRE|SMMU_MMU500_ACTLR_CMTLB;
	return 0;
}

void smmu_qcom_release_actlr(arm_smmu_hw*hw){
	if(!hw)return;
	free(hw->actlr_defs);
	hw->actlr_defs=NULL;
	hw->actlr_count=0;
}

int smmu_qcom_parse_actlr(arm_smmu_hw*hw){
	int count;
	if(!hw||!hw->dev)return EINVAL;
	if(!hw->profile||!hw->profile->qcom||!hw->profile->mmu500)return 0;
	count=of_count_u32(&hw->dev->of,"qcom,actlr");
	if(count==-FDT_ERR_NOTFOUND||!count)return 0;
	if(count<0||count%3)return EINVAL;
	if(hw->actlr_defs)return EALREADY;
	if((size_t)(count/3)>SIZE_MAX/sizeof(*hw->actlr_defs))return EOVERFLOW;
	hw->actlr_defs=zalloc((size_t)(count/3)*sizeof(*hw->actlr_defs));
	if(!hw->actlr_defs)return ENOMEM;
	for(int i=0;i<count;i+=3){
		arm_smmu_actlr_def*entry=&hw->actlr_defs[hw->actlr_count];
		uint32_t id,mask;
		if(of_read_u32_index(&hw->dev->of,"qcom,actlr",i,&id)||
			of_read_u32_index(&hw->dev->of,"qcom,actlr",i+1,&mask)||
			of_read_u32_index(&hw->dev->of,"qcom,actlr",i+2,&entry->value)||
			id>UINT16_MAX||mask>UINT16_MAX){
			smmu_qcom_release_actlr(hw);
			return EINVAL;
		}
		entry->id=(uint16_t)id,entry->mask=(uint16_t)mask;
		hw->actlr_count++;
	}
	return 0;
}

bool smmu_qcom_private_context(arm_smmu_hw*hw,device*consumer){
	if(!hw->profile||!hw->profile->qcom||!hw->profile->mmu500)return false;
	return hw->actlr_count||client_actlr(hw,consumer);
}

int smmu_qcom_select_actlr(arm_smmu_domain*domain,device*consumer,
	const iommu_fwspec*specs,unsigned count){
	arm_smmu_hw*hw=domain->hw;
	uint32_t value=0;
	bool found=false;
	if(!hw->profile||!hw->profile->qcom||!hw->profile->mmu500||domain->core.dma_direct)return 0;
	for(unsigned i=0;i<count;i++){
		uint32_t id,mask;
		if(!specs[i].args_count||specs[i].args_count>2U)return EINVAL;
		id=specs[i].args[0],mask=specs[i].args_count>1U?specs[i].args[1]:0U;
		if(id>UINT16_MAX||mask>UINT16_MAX)return EINVAL;
		for(unsigned j=0;j<hw->actlr_count;j++){
			arm_smmu_actlr_def*entry=&hw->actlr_defs[j];
			if((mask&~entry->mask)||((id^entry->id)&~entry->mask))continue;
			if(found&&value!=entry->value)return EINVAL;
			value=entry->value,found=true;
		}
	}
	if(!found)value=client_actlr(hw,consumer),found=value!=0;
	if(domain->attach_refs){
		if(found&&(!domain->has_actlr||domain->actlr!=value))return EINVAL;
		return 0;
	}
	domain->actlr=value,domain->has_actlr=found;
	return 0;
}
