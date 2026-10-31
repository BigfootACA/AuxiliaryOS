/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_RPM_CLOCK_PROFILE_SDM660_H
#define KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_RPM_CLOCK_PROFILE_SDM660_H

#include"qcom-rpm-clock.h"

#define RPM_CLOCK(_name,_clock,_type,_id,_key,_rate,_flags) { \
	.name=(_name),.clock_id=(_clock),.type=(_type),.id=(_id), \
	.key=(_key),.rate=(_rate),.flags=(_flags), \
}
#define RPM_PAIR(_name,_clock,_type,_id,_key,_rate,_flags) \
	RPM_CLOCK(_name,_clock,_type,_id,_key,_rate,_flags), \
	RPM_CLOCK(_name "_a",(_clock)+1,_type,_id,_key,_rate, \
		(_flags)|QCOM_RPM_CLOCK_ACTIVE_ONLY)

static const qcom_rpm_clock_desc sdm660_rpm_clocks[]={
	RPM_CLOCK("bi_tcxo_clk",0,QCOM_RPM_CLK_MISC,0,QCOM_RPM_KEY_ENABLE,
		19200000U,QCOM_RPM_CLOCK_BRANCH|QCOM_RPM_CLOCK_CRITICAL),
	RPM_CLOCK("bi_tcxo_a_clk",1,QCOM_RPM_CLK_MISC,0,QCOM_RPM_KEY_ENABLE,
		19200000U,QCOM_RPM_CLOCK_BRANCH|QCOM_RPM_CLOCK_ACTIVE_ONLY),
	RPM_CLOCK("qdss_clk",8,QCOM_RPM_CLK_MISC,1,QCOM_RPM_KEY_STATE,
		INT_MAX,0),
	RPM_CLOCK("qdss_a_clk",9,QCOM_RPM_CLK_MISC,1,QCOM_RPM_KEY_STATE,
		INT_MAX,QCOM_RPM_CLOCK_ACTIVE_ONLY),
	RPM_PAIR("ipa_clk",68,QCOM_RPM_CLK_IPA,0,QCOM_RPM_KEY_RATE,
		INT_MAX,0),
	RPM_PAIR("ce1_clk",70,QCOM_RPM_CLK_CE,0,QCOM_RPM_KEY_RATE,
		INT_MAX,0),
	RPM_PAIR("rf_clk1",14,QCOM_RPM_CLK_BUF_A,4,QCOM_RPM_KEY_SOFTWARE,
		19200000U,QCOM_RPM_CLOCK_BRANCH),
	RPM_PAIR("div_clk1",46,QCOM_RPM_CLK_BUF_A,11,QCOM_RPM_KEY_SOFTWARE,
		19200000U,QCOM_RPM_CLOCK_BRANCH),
	RPM_PAIR("ln_bb_clk1",74,QCOM_RPM_CLK_BUF_A,8,QCOM_RPM_KEY_SOFTWARE,
		19200000U,QCOM_RPM_CLOCK_BRANCH),
	RPM_PAIR("ln_bb_clk2",82,QCOM_RPM_CLK_BUF_A,2,QCOM_RPM_KEY_SOFTWARE,
		19200000U,QCOM_RPM_CLOCK_BRANCH),
	RPM_PAIR("ln_bb_clk3",94,QCOM_RPM_CLK_BUF_A,3,QCOM_RPM_KEY_SOFTWARE,
		19200000U,QCOM_RPM_CLOCK_BRANCH),
	RPM_PAIR("rf_clk1_pin",22,QCOM_RPM_CLK_BUF_A,4,
		QCOM_RPM_KEY_PIN_CTRL,19200000U,QCOM_RPM_CLOCK_BRANCH),
	RPM_PAIR("ln_bb_clk1_pin",96,QCOM_RPM_CLK_BUF_A,1,
		QCOM_RPM_KEY_PIN_CTRL,19200000U,QCOM_RPM_CLOCK_BRANCH),
	RPM_PAIR("ln_bb_clk2_pin",98,QCOM_RPM_CLK_BUF_A,2,
		QCOM_RPM_KEY_PIN_CTRL,19200000U,QCOM_RPM_CLOCK_BRANCH),
	RPM_PAIR("ln_bb_clk3_pin",84,QCOM_RPM_CLK_BUF_A,3,
		QCOM_RPM_KEY_PIN_CTRL,19200000U,QCOM_RPM_CLOCK_BRANCH),
	RPM_PAIR("pcnoc_clk",92,QCOM_RPM_CLK_BUS,0,QCOM_RPM_KEY_RATE,
		19200000U,QCOM_RPM_CLOCK_CRITICAL),
};

static const qcom_rpm_clock_desc sdm660_rpm_aggre2={
	.name="aggre2_noc_clk",.clock_id=0,.type=QCOM_RPM_CLK_AGGR,.id=2,
	.key=QCOM_RPM_KEY_RATE,.rate=1000U,
};
static const qcom_rpm_clock_desc sdm660_rpm_bimc={
	.name="bimc_clk",.clock_id=0,.type=QCOM_RPM_CLK_MEM,.id=0,
	.key=QCOM_RPM_KEY_RATE,.rate=INT_MAX,
};
static const qcom_rpm_clock_desc sdm660_rpm_snoc={
	.name="snoc_clk",.clock_id=0,.type=QCOM_RPM_CLK_BUS,.id=1,
	.key=QCOM_RPM_KEY_RATE,.rate=INT_MAX,
};
static const qcom_rpm_clock_desc sdm660_rpm_cnoc={
	.name="cnoc_clk",.clock_id=0,.type=QCOM_RPM_CLK_BUS,.id=2,
	.key=QCOM_RPM_KEY_RATE,.rate=INT_MAX,
};
static const qcom_rpm_clock_desc sdm660_rpm_mmssnoc_axi={
	.name="mmssnoc_axi_rpm_clk",.clock_id=0,.type=QCOM_RPM_CLK_MMAXI,.id=0,
	.key=QCOM_RPM_KEY_RATE,.rate=INT_MAX,
};

static const qcom_rpm_clock_desc*const sdm660_rpm_icc_clocks[]={
	&sdm660_rpm_aggre2,
	&sdm660_rpm_bimc,
	&sdm660_rpm_snoc,
	&sdm660_rpm_cnoc,
	&sdm660_rpm_mmssnoc_axi,
};

static const qcom_rpm_clock_profile sdm660_rpm_profile={
	.compatible="qcom,rpmcc-sdm660",
	.clocks=sdm660_rpm_clocks,
	.num_clocks=ARRAY_SIZE(sdm660_rpm_clocks),
	.icc_clocks=sdm660_rpm_icc_clocks,
	.num_icc_clocks=ARRAY_SIZE(sdm660_rpm_icc_clocks),
};

static const qcom_rpm_clock_profile*const sdm660_rpm_profiles[]={
	&sdm660_rpm_profile,
};

const qcom_rpm_clock_profile_group qcom_rpm_clock_sdm660_profiles={
	.profiles=sdm660_rpm_profiles,
	.count=ARRAY_SIZE(sdm660_rpm_profiles),
};

#endif
