#define TAG "arm-smmu-resources"
#include"arm-smmu.h"
#include<kernel/time/timer.h>

#define SMMU_QCOM_IMPL_DEF1_PAGE       6U
#define SMMU_QCOM_LOCAL_HALT_REQUEST   BIT(2)
#define SMMU_QCOM_LOCAL_HALT_IDLE      BIT(3)
#define SMMU_QCOM_HALT_TIMEOUT_US      30000U
#define SMMU_QCOM_HALT_FALLBACK_POLLS  30000U

static uint32_t smmu_qcom_halt_offset(arm_smmu_hw*hw){
	return SMMU_QCOM_IMPL_DEF1_PAGE<<hw->pgshift;
}

static void smmu_qcom_resume(arm_smmu_hw*hw,uint32_t offset){
	uint32_t value=smmu_read(hw,offset);
	smmu_write(hw,offset,value&~SMMU_QCOM_LOCAL_HALT_REQUEST);
}

static void smmu_qcom_halt(arm_smmu_hw*hw,uint32_t offset){
	bool timed=timer_is_initialized();
	uint64_t start=0,ticks=0;
	uint32_t value=smmu_read(hw,offset);
	if(timed){
		start=timer_read_tick();
		ticks=MAX((timer_read_freq()*SMMU_QCOM_HALT_TIMEOUT_US+999999U)/1000000U,1U);
	}
	smmu_write(hw,offset,value|SMMU_QCOM_LOCAL_HALT_REQUEST);
	for(unsigned poll=0;;poll++){
		if(smmu_read(hw,offset)&SMMU_QCOM_LOCAL_HALT_IDLE)return;
		if(timed&&timer_read_tick()-start>=ticks)break;
		if(!timed&&poll>=SMMU_QCOM_HALT_FALLBACK_POLLS)break;
		cpu_relax();
	}
}

int smmu_parse_impl_defs(arm_smmu_hw*hw){
	int count;
	if(unlikely(!hw||!hw->dev))return EINVAL;
	count=of_count_u32(&hw->dev->of,"attach-impl-defs");
	if(count==-FDT_ERR_NOTFOUND)return 0;
	if(count<0||count%2)return EINVAL;
	if(!count)return 0;
	if((size_t)(count/2)>SIZE_MAX/sizeof(*hw->impl_defs))return EOVERFLOW;
	hw->impl_defs=zalloc((size_t)(count/2)*sizeof(*hw->impl_defs));
	if(unlikely(!hw->impl_defs))return ENOMEM;
	for(int index=0;index<count;index+=2){
		arm_smmu_impl_def*entry=&hw->impl_defs[hw->impl_def_count];
		if(
			of_read_u32_index(&hw->dev->of,"attach-impl-defs",index,&entry->offset)||
			of_read_u32_index(&hw->dev->of,"attach-impl-defs",index+1,&entry->value)||
			(entry->offset&3U)||smmu_check(hw,entry->offset,sizeof(uint32_t))
		){
			smmu_release_impl_defs(hw);
			return EINVAL;
		}
		hw->impl_def_count++;
	}
	return 0;
}

int smmu_apply_impl_defs(arm_smmu_hw*hw){
	uint32_t halt;
	if(unlikely(!hw))return EINVAL;
	if(!hw->impl_def_count)return 0;
	if(!hw->profile||!hw->profile->qcom||hw->profile->mmu500)return ENOTSUP;
	halt=smmu_qcom_halt_offset(hw);
	if(smmu_check(hw,halt,sizeof(uint32_t))!=0)return ERANGE;
	smmu_qcom_halt(hw,halt);
	for(unsigned index=0;index<hw->impl_def_count;index++)
		smmu_write(hw,hw->impl_defs[index].offset,hw->impl_defs[index].value);
	mem_barrier();
	smmu_qcom_resume(hw,halt);
	return 0;
}

void smmu_release_impl_defs(arm_smmu_hw*hw){
	if(!hw)return;
	free(hw->impl_defs);
	hw->impl_defs=NULL;
	hw->impl_def_count=0;
}

int smmu_prepare_regulators(arm_smmu_hw*hw){
	int count,r;
	if(unlikely(!hw||!hw->dev))return EINVAL;
	count=of_count_string(&hw->dev->of,"qcom,regulator-names");
	if(count==-FDT_ERR_NOTFOUND)return 0;
	if(count<0)return EINVAL;
	if(!count)return 0;
	if((size_t)count>SIZE_MAX/sizeof(*hw->regulators))return EOVERFLOW;
	hw->regulators=zalloc((size_t)count*sizeof(*hw->regulators));
	if(unlikely(!hw->regulators))return ENOMEM;
	for(int index=0;index<count;index++){
		char*name=of_read_string_index(&hw->dev->of,"qcom,regulator-names",index,NULL);
		regulator*supply;
		if(!name||!*name){
			r=EINVAL;
			goto fail;
		}
		if(!(supply=regulator_get(hw->dev,name))){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		hw->regulators[hw->regulator_count++]=supply;
		if((r=regulator_enable(supply))!=0)goto fail;
		hw->regulator_enabled++;
	}
	return 0;
fail:
	{
		int cleanup=smmu_release_regulators(hw);
		return cleanup?:r;
	}
}

int smmu_release_regulators(arm_smmu_hw*hw){
	int r;
	if(!hw)return EINVAL;
	while(hw->regulator_enabled){
		regulator*supply=hw->regulators[hw->regulator_enabled-1U];
		if((r=regulator_disable(supply))!=0)return r;
		hw->regulator_enabled--;
	}
	while(hw->regulator_count)regulator_put(hw->regulators[--hw->regulator_count]);
	free(hw->regulators);
	hw->regulators=NULL;
	return 0;
}
