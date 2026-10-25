/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/connections/pinctrl/qcom/qcom-msm.h"
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<string.h>

static int qcom_pinctrl_kaanapali_selftest(void){
	const struct msm_pinctrl_soc_data*mainline=&qcom_kaanapali_pinctrl;
	const struct msm_pinctrl_soc_data*downstream=&qcom_canoe_pinctrl;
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
	check(mainline->npins==221&&mainline->ngpios==218,"size Kaanapali TLMM pins");
	check(mainline->nfunctions==146&&mainline->ngroups==221,"size Kaanapali TLMM functions and groups");
	check(downstream->pins==mainline->pins&&downstream->groups==mainline->groups,"share Canoe TLMM pin data");
	check(downstream->reg_base==0x100000,"offset Canoe TLMM register window");
	check(strcmp(mainline->pins[217].name,"UFS_RESET")==0,"name Kaanapali UFS reset pin");
	check(strcmp(mainline->pins[218].name,"SDC2_CLK")==0,"name Kaanapali SDC2 clock pin");
	check(mainline->groups[217].grp.pins[0]==217,"map UFS reset group");
	check(mainline->groups[220].grp.pins[0]==220,"map SDC2 data group");
	log_info("=== Qualcomm pinctrl self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_pinctrl,"qcom-msm-pinctrl","Qualcomm TLMM SoC data self test",qcom_pinctrl_kaanapali_selftest,SELFTEST_DEFAULT);
