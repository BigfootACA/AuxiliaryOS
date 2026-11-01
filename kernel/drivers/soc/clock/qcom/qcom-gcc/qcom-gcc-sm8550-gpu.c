/* SPDX-License-Identifier: GPL-2.0-only */
#include"qcom-gcc-types.h"

/* Linux gpucc-sm8550.c; IDs follow qcom,sm8550-gpucc.h. */
static const qcom_gcc_parent_desc parents[]={
	{NULL,-1,0,0U},{NULL,19,-1,3U},{NULL,-1,1,5U},{NULL,-1,2,6U},
	{NULL,13,-1,0U},{NULL,10,-1,0U},{NULL,21,-1,0U},
};
static const qcom_gcc_rate rates[]={
	{19200000U,0U,1U,0U,0U},
	{200000000U,5U,5U,0U,0U},{220000000U,3U,3U,0U,0U},
	{500000000U,3U,3U,0U,0U},{550000000U,3U,3U,0U,0U},
	{200000000U,5U,5U,0U,0U},{300000000U,5U,3U,0U,0U},
	{400000000U,5U,2U,0U,0U},
};
static const qcom_gcc_clock_desc clocks[23]={
	[0]={.name="gpu_cc_ahb_clk",.type=QCOM_CLK_BRANCH,.flags=QCOM_CLK_RATE_PARENT,
		.reg=0x911cU,.mask=1U,.halt_reg=0x911cU,.halt_check=QCOM_BRANCH_HALT_DELAY,
		.branch_mode=2U,.parent_start=4U,.parent_count=1U},
	[3]={.name="gpu_cc_cx_gmu_clk",.type=QCOM_CLK_BRANCH,
		.flags=QCOM_CLK_RATE_PARENT|QCOM_CLK_NO_DISABLE,.reg=0x913cU,.mask=1U,
		.halt_reg=0x913cU,.halt_check=QCOM_BRANCH_VOTED,.branch_mode=2U,.parent_start=5U,.parent_count=1U},
	[4]={.name="gpu_cc_cxo_aon_clk",.type=QCOM_CLK_BRANCH,.flags=QCOM_CLK_NO_DISABLE,
		.reg=0x9004U,.mask=1U,.halt_reg=0x9004U,.branch_mode=2U,.parent_start=6U,.parent_count=1U},
	[5]={.name="gpu_cc_cxo_clk",.type=QCOM_CLK_BRANCH,.reg=0x9144U,.mask=1U,
		.halt_reg=0x9144U,.branch_mode=2U,.parent_start=6U,.parent_count=1U},
	[6]={.name="gpu_cc_demet_clk",.type=QCOM_CLK_BRANCH,.flags=QCOM_CLK_NO_DISABLE,
		.reg=0x900cU,.mask=1U,.halt_reg=0x900cU,.branch_mode=2U,.parent_start=6U,.parent_count=1U},
	[10]={.name="gpu_cc_gmu_clk_src",.type=QCOM_CLK_RCG2,
		.flags=QCOM_CLK_RATE_PARENT|QCOM_CLK_RCG_SHARED,.reg=0x9318U,.width=5U,
		.rate_count=5U,.parent_count=4U},
	[11]={.name="gpu_cc_hlos1_vote_gpu_smmu_clk",.type=QCOM_CLK_BRANCH,
		.reg=0x7000U,.mask=1U,.halt_reg=0x7000U,.halt_check=QCOM_BRANCH_VOTED,.branch_mode=2U},
	[12]={.name="gpu_cc_hub_aon_clk",.type=QCOM_CLK_BRANCH,
		.flags=QCOM_CLK_RATE_PARENT|QCOM_CLK_NO_DISABLE,.reg=0x93e8U,.mask=1U,
		.halt_reg=0x93e8U,.branch_mode=2U,.parent_start=4U,.parent_count=1U},
	[13]={.name="gpu_cc_hub_clk_src",.type=QCOM_CLK_RCG2,
		.flags=QCOM_CLK_RATE_PARENT|QCOM_CLK_RCG_SHARED,.reg=0x93ecU,.width=5U,
		.rate_start=5U,.rate_count=3U,.parent_count=4U},
	[14]={.name="gpu_cc_hub_cx_int_clk",.type=QCOM_CLK_BRANCH,
		.flags=QCOM_CLK_RATE_PARENT|QCOM_CLK_NO_DISABLE,.reg=0x9148U,.mask=1U,
		.halt_reg=0x9148U,.halt_check=QCOM_BRANCH_VOTED,.branch_mode=2U,.parent_start=4U,.parent_count=1U},
	[18]={.name="gpu_cc_pll0",.type=QCOM_CLK_PLL,.shift=QCOM_PLL_TYPE_LUCID_OLE,
		.width=16U,.parent_count=1U},
	[19]={.name="gpu_cc_pll1",.type=QCOM_CLK_PLL,.reg=0x1000U,.shift=QCOM_PLL_TYPE_LUCID_OLE,
		.width=16U,.parent_count=1U},
	[21]={.name="gpu_cc_xo_clk_src",.type=QCOM_CLK_RCG2,.flags=QCOM_CLK_RCG_SHARED,
		.reg=0x9010U,.width=5U,.rate_count=1U,.parent_count=1U},
};
static const qcom_gcc_pll_config plls[]={
	{.type=QCOM_PLL_TYPE_LUCID_OLE,.l=0x1eU,.alpha=0xbaaaU,
		.config_ctl=0x20485699U,.config_ctl_hi=0x182261U,.config_ctl_hi1=0x82aa299cU,
		.user_ctl_hi=5U,.test_ctl_hi=3U,.test_ctl_hi1=0x9000U,.test_ctl_hi2=0x34U},
	{.type=QCOM_PLL_TYPE_LUCID_OLE,.offset=0x1000U,.l=0x16U,.alpha=0xeaaaU,
		.config_ctl=0x20485699U,.config_ctl_hi=0x182261U,.config_ctl_hi1=0x82aa299cU,
		.user_ctl_hi=5U,.test_ctl_hi=3U,.test_ctl_hi1=0x9000U,.test_ctl_hi2=0x34U},
};
static const qcom_gcc_reg_init inits[]={
	{0U,0x9004U,1U,1U},{0U,0x900cU,1U,1U},
};
static const qcom_gcc_gdsc_desc domains[]={
	{.name="gpu_cc_cx_gdsc",.gdscr=0x9108U,.hw_ctrl=0x953cU,
		.flags=QCOM_GDSC_RETAIN_FF|QCOM_GDSC_VOTABLE,.pwrsts=5U,
		.en_rest_wait=2U,.en_few_wait=2U,.clk_dis_wait=15U,.parent=-1},
	{.name="gpu_cc_gx_gdsc",.gdscr=0x905cU,.clamp_io=0x9504U,
		.flags=QCOM_GDSC_RETAIN_FF|QCOM_GDSC_CLAMP_IO|QCOM_GDSC_POLL_CFG,.pwrsts=5U,
		.en_rest_wait=2U,.en_few_wait=2U,.clk_dis_wait=15U,.parent=-1,.dummy_on=true},
};
static const qcom_gcc_profile profile={
	.compatible="qcom,sm8550-gpucc",.clocks=clocks,.num_clocks=ARRAY_SIZE(clocks),
	.parents=parents,.num_parents=ARRAY_SIZE(parents),.rates=rates,.num_rates=ARRAY_SIZE(rates),
	.gdscs=domains,.num_gdscs=ARRAY_SIZE(domains),
	.pll_configs=plls,.num_pll_configs=ARRAY_SIZE(plls),
	.inits=inits,.num_inits=ARRAY_SIZE(inits),.num_banks=1U,
};
static const qcom_gcc_profile*const single=&profile;
static const char*const inputs[]={"bi_tcxo","gpll0_out_main","gpll0_out_main_div"};
/* Only IDs used by the GPU and its SMMU are exposed by this binding. */
static const uint16_t clock_ids[]={
	0U,UINT16_MAX,UINT16_MAX,3U,UINT16_MAX,5U,UINT16_MAX,UINT16_MAX,
	UINT16_MAX,UINT16_MAX,UINT16_MAX,UINT16_MAX,UINT16_MAX,UINT16_MAX,UINT16_MAX,11U,
	UINT16_MAX,UINT16_MAX,14U,
};
static const qcom_gcc_binding binding={
	.compatible="qcom,kalama-gpucc",.profile=&profile,
	.input_names=inputs,.num_input_names=ARRAY_SIZE(inputs),
	.clock_ids=clock_ids,.num_clock_ids=ARRAY_SIZE(clock_ids),
};
static const qcom_gcc_supply supplies[]={
	{"vdd_cx",129U},{"vdd_mx",129U},{"vdd_mxc",129U},
};
const qcom_gcc_profile_group qcom_gcc_sm8550_gpu_profiles={
	.profiles=&single,.count=1U,.bindings=&binding,.num_bindings=1U,
	.supplies=supplies,.num_supplies=ARRAY_SIZE(supplies),
};
