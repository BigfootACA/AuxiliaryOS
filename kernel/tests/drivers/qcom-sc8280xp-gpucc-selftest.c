/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/soc/clock/qcom/qcom-gcc/core/qcom-gcc-private.h"
#include<kernel/tests/selftest.h>

static int qcom_sc8280xp_gpucc_selftest(void){
	const qcom_gcc_profile*profile=qcom_gcc_find_profile(&qcom_gcc_sc8280xp_profiles,"qcom,sc8280xp-gpucc");
	qcom_gcc_bank bank={.size=0x9000U};
	qcom_gcc_data data={.banks=&bank,.num_banks=1U,.profile=profile};
	device dev={.data=&data};
	clk_provider provider={.dev=&dev,.clock_cells=1U};
	clk_hw hws[20],*slots[20];
	const unsigned ids[]={5U,8U,2U,16U,19U};
	unsigned passed=0,failed=0;
	#define check(c,s) do{if(c)passed++;else{failed++;log_error("FAIL: %s",s);}}while(0)
	check(profile&&profile->num_clocks==ARRAY_SIZE(hws),"resolve SC8280XP GPUCC binding");
	if(!profile||profile->num_clocks!=ARRAY_SIZE(hws))return EIO;
	bank.base=zalloc(bank.size);
	if(!bank.base)return ENOMEM;
	for(unsigned i=0;i<ARRAY_SIZE(slots);i++)slots[i]=profile->clocks[i].name?&hws[i]:NULL;
	data.hws=slots;
	check(!qcom_gcc_validate(&data),"validate complete SC8280XP GPUCC resources");
	for(unsigned i=0;i<ARRAY_SIZE(ids);i++)
		check(qcom_gcc_xlate(&provider,ids+i,1U)==slots[ids[i]]&&slots[ids[i]],
			"resolve GMU, CXO, AHB, hub and SMMU clocks from the live binding");
	const qcom_gcc_clock_desc*desc=&profile->clocks[8];
	check(desc->reg==0x109cU&&desc->mask==1U&&
		(desc->flags&QCOM_CLK_NO_DISABLE)&&profile->parents[desc->parent_start].input==0,
		"expose the sourced always-on CXO gate with its oscillator parent");
	qcom_gcc_clock clock={.owner=&data,.desc=desc};
	clock.hw.private=&clock;
	const clk_ops*ops=qcom_clock_ops(QCOM_CLK_BRANCH);
	check(!ops->enable(&clock.hw)&&(*(uint32_t*)(bank.base+0x109cU)&1U),
		"enable the CXO clock through the normal branch implementation");
	ops->disable(&clock.hw);
	check((*(uint32_t*)(bank.base+0x109cU)&1U)!=0,
		"retain the always-on CXO gate when the GMU releases its clock");
	check(profile->num_gdscs==2U&&profile->gdscs[0].gdscr==0x106cU&&
		profile->gdscs[1].gdscr==0x100cU,"retain the source CX and GX domain map");
	log_info("SC8280XP GPUCC self test: %u passed, %u failed",passed,failed);
	free(bank.base);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(qcom_sc8280xp_gpucc,"qcom-sc8280xp-gpucc","SC8280XP GPU clock bindings",qcom_sc8280xp_gpucc_selftest,SELFTEST_DEFAULT);
