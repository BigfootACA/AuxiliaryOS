/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/soc/clock/qcom/qcom-gcc/core/qcom-gcc-private.h"
#include<kernel/tests/selftest.h>

static int qcom_sdm845_gpucc_selftest(void){
	const qcom_gcc_profile_group*group=&qcom_gcc_sdm845_gpu_legacy_profiles;
	const qcom_gcc_profile*profile=qcom_gcc_find_profile(group,"qcom,gpucc-sdm845-v2");
	const qcom_gcc_profile*mainline=qcom_gcc_find_profile(&qcom_gcc_sdm845_profiles,"qcom,sdm845-gpucc");
	qcom_gcc_bank bank={.size=0x9000U};
	qcom_gcc_data data={.banks=&bank,.num_banks=1U,.profile=profile};
	device dev={.data=&data};
	clk_provider provider={.dev=&dev,.clock_cells=1U};
	clk_hw hw[4],*hws[]={hw,hw+1U,hw+2U,hw+3U};
	const unsigned ids[]={4U,10U,17U,24U},internal[]={0U,1U,3U,2U};
	unsigned passed=0,failed=0;
	#define check(c,s) do{if(c)passed++;else{failed++;log_error("FAIL: %s",s);}}while(0)
	check(profile&&mainline&&group->num_bindings==1U,"resolve both SDM845 GPUCC namespaces");
	if(!profile||!mainline||group->num_bindings!=1U)return EIO;
	bank.base=zalloc(bank.size);
	if(!bank.base)return ENOMEM;
	data.binding=group->bindings,data.hws=hws;
	check(!qcom_gcc_validate(&data)&&!profile->num_gdscs&&profile->clocks==mainline->clocks,
		"share clock register data while leaving regulator GDSCs under their provider");
	for(unsigned i=0;i<ARRAY_SIZE(ids);i++)
		check(qcom_gcc_xlate(&provider,ids+i,1U)==hws[internal[i]],
			"translate downstream GMU, CXO, PLL and RCG clock IDs");
	unsigned absent[]={0U,1U,2U,3U,5U,11U,27U,28U,UINT_MAX};
	bool rejected=true;
	for(unsigned i=0;i<ARRAY_SIZE(absent);i++)if(qcom_gcc_xlate(&provider,absent+i,1U))rejected=false;
	check(rejected,"reject unsupported downstream IDs without aliasing a live gate");
	check(profile->clocks[0].reg==0x1098U&&profile->clocks[1].reg==0x109cU&&
		profile->clocks[2].reg==0x1120U&&profile->rates[1].rate==200000000U,
		"retain the source GMU branch, oscillator and 200 MHz RCG configuration");
	check(group->num_supplies==2U&&group->supplies[0].min_uV==129U&&group->supplies[1].min_uV==49U,
		"use sourced downstream CX and MX ARC floors including the level offset");
	log_info("SDM845 GPUCC self test: %u passed, %u failed",passed,failed);
	free(bank.base);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(qcom_sdm845_gpucc,"qcom-sdm845-gpucc","SDM845 GPU clock bindings",qcom_sdm845_gpucc_selftest,SELFTEST_DEFAULT);
