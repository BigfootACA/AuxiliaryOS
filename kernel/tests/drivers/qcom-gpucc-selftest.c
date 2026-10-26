/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/soc/clock/qcom/qcom-gcc/core/qcom-gcc-private.h"
#include<kernel/tests/selftest.h>

static int qcom_gpucc_selftest(void){
	static const unsigned ids[]={0U,2U,4U,6U,7U,8U,10U,11U,12U,15U,17U,18U,19U,20U,21U,22U,23U,24U};
	const qcom_gcc_profile*mainline=qcom_gcc_find_profile(&qcom_gcc_sm8750_gpu_profiles,"qcom,sm8750-gpucc");
	const qcom_gcc_profile*downstream=qcom_gcc_find_profile(&qcom_gcc_sm8750_gpu_profiles,"qcom,sun-gpucc");
	qcom_gcc_bank bank={.size=0x9800U};
	qcom_gcc_data data={.banks=&bank,.num_banks=1U};
	unsigned passed=0,failed=0;
	int error;
	#define check(condition,name) do{if(condition){passed++;log_debug("pass: %s",name);}else{failed++;log_error("FAIL: %s",name);}}while(0)
	check(mainline&&downstream,"resolve both SM8750 GPUCC bindings");
	if(!mainline||!downstream)return EIO;
	check(mainline->num_gdscs==1U&&downstream->num_gdscs==3U,
		"mainline exposes CX; downstream retains SMMU and GMU child domains");
	check(mainline->clocks==downstream->clocks&&mainline->resets==downstream->resets,
		"share GPUCC register and reset data without renumbering IDs");
	bank.base=zalloc(bank.size);
	if(!bank.base)return ENOMEM;
	data.profile=mainline;
	check(!qcom_gcc_validate(&data),"validate mainline GPUCC register ranges");
	data.profile=downstream;
	check(!qcom_gcc_validate(&data),"validate downstream GPUCC register ranges");
	for(unsigned index=0;index<ARRAY_SIZE(ids);index++){
		unsigned id=ids[index];
		check(id<mainline->num_clocks&&mainline->clocks[id].name,
			"preserve each supported GPUCC clock ID");
	}
	check(!mainline->clocks[1U].name&&!mainline->clocks[5U].name,
		"critical always-on GPU clocks stay outside consumer gates");
	check(mainline->clocks[17U].reg==0x7000U&&mainline->clocks[4U].reg==0x90d4U,
		"use GPU SMMU and GMU clock registers from SM8750 data");
	data.reset=(reset_controller){.private=&data};
	for(unsigned id=0;id<mainline->num_resets;id++){
		const qcom_gcc_reset_desc*reset=&mainline->resets[id];
		if(!reset->valid)continue;
		*(uint32_t*)(bank.base+reset->reg)=BIT(8);
		error=qcom_reset_ops.assert_reset(&data.reset,id);
		check(!error&&(*(uint32_t*)(bank.base+reset->reg)==(BIT(8)|BIT(0))),
			"GPUCC reset assertion preserves unrelated bits");
		error=qcom_reset_ops.deassert_reset(&data.reset,id);
		check(!error&&(*(uint32_t*)(bank.base+reset->reg)==BIT(8)),
			"GPUCC reset deassertion preserves unrelated bits");
	}
	check(qcom_reset_ops.assert_reset(&data.reset,3U)==ENOTSUP,
		"reject an unimplemented GPUCC reset ID");
	bank.size=0x9000U;
	check(qcom_gcc_validate(&data)==ERANGE,"reject a truncated GPUCC MMIO window");
	log_info("=== Qualcomm GPUCC self test: %u passed, %u failed ===",passed,failed);
	#undef check
	free(bank.base);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_gpucc,"qcom-gpucc","SM8750 GPU clock binding self test",qcom_gpucc_selftest,SELFTEST_DEFAULT);
