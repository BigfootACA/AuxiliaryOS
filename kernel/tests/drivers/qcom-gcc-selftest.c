/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/soc/clock/qcom/qcom-gcc/core/qcom-gcc-private.h"
#include<kernel/tests/selftest.h>

static int qcom_gcc_sdm845_dispcc_selftest(void){
	static const unsigned expected[41]={
		0,1,2,3,4,5,6,7,
		28,29,30,31,32,33,34,35,36,37,38,
		8,9,10,11,12,13,14,15,16,17,18,
		UINT_MAX,UINT_MAX,
		19,20,21,22,23,24,25,26,27,
	};
	const qcom_gcc_profile*profile;
	clk_hw *clocks;
	clk_hw*hws[39];
	qcom_gcc_data data={0};
	of_match match={"qcom,dispcc-sdm845-v2",&qcom_gcc_sdm845_profiles};
	device dev={0};
	clk_provider provider={0};
	unsigned passed=0,failed=0;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	profile=qcom_gcc_find_compatible_profile(&qcom_gcc_sdm845_profiles,match.compatible);
	check(profile&&strcmp(profile->compatible,"qcom,sdm845-dispcc")==0,"resolve downstream SDM845 v2 DISP_CC profile");
	check(
		qcom_gcc_find_compatible_profile(&qcom_gcc_sdm845_profiles,"qcom,dispcc-sdm845")==profile,
		"resolve downstream SDM845 DISP_CC profile"
	);
	check(
		qcom_gcc_find_compatible_profile(&qcom_gcc_sdm845_profiles,"qcom,sdm845-dispcc")==profile,
		"preserve mainline SDM845 DISP_CC profile"
	);
	if(!profile)return EIO;
	clocks = zalloc(ARRAY_SIZE(hws) * sizeof(*clocks));
	if (!clocks)
		return ENOMEM;
	for(unsigned id=0;id<ARRAY_SIZE(hws);id++)hws[id]=&clocks[id];
	data.profile=profile;
	data.hws=hws;
	dev.data=&data;
	dev.of.match=&match;
	provider.dev=&dev;
	provider.clock_cells=1;
	for(unsigned id=0;id<ARRAY_SIZE(expected);id++){
		uint32_t args[]={id};
		clk_hw*translated=qcom_gcc_xlate(&provider,args,ARRAY_SIZE(args));
		if(expected[id]==UINT_MAX)
			check(!translated,"reject unsupported downstream SDM845 DISP_CC clock ID");
		else check(translated==hws[expected[id]],"translate downstream SDM845 DISP_CC clock ID");
	}
	match.compatible="qcom,sdm845-dispcc";
	for(unsigned id=0;id<ARRAY_SIZE(hws);id++){
		uint32_t args[]={id};
		check(qcom_gcc_xlate(&provider,args,ARRAY_SIZE(args))==hws[id],"preserve mainline SDM845 DISP_CC clock ID");
	}
	log_info("=== Qualcomm GCC self test: %u passed, %u failed ===",passed,failed);
	#undef check
	free(clocks);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_gcc,"qcom-gcc","Qualcomm GCC binding self test",qcom_gcc_sdm845_dispcc_selftest,SELFTEST_DEFAULT);
