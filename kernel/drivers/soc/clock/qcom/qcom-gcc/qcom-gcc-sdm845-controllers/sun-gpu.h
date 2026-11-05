#ifndef KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_GCC_SDM845_CONTROLLERS_SUN_GPU_H
#define KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_GCC_SDM845_CONTROLLERS_SUN_GPU_H
#include "../qcom-gcc-types.h"

/*
 * The SM8750 GPU clock controller, from downstream gpucc-sun.c, numbered as
 * its qcom,gpucc-sun.h binding. Its inputs are bi_tcxo, gpll0_out_main and
 * gpll0_out_main_div; the clocks it only keeps on at probe are left out.
 */
static const qcom_gcc_rate sun_gpu_rates[]={
	{19200000U,0U,1U,0U,0U},
	{500000000U,2U,1U,0U,0U},
	{650000000U,2U,1U,0U,0U},
	{687500000U,2U,1U,0U,0U},
	{200000000U,5U,5U,0U,0U},
	{300000000U,5U,3U,0U,0U},
	{400000000U,5U,2U,0U,0U},
};
static const qcom_gcc_divider sun_gpu_dividers[]={
	{1U,2U},
};
static const qcom_gcc_pll_config sun_gpu_pll_configs[]={
	{0U,4U,0x0U,0x34U,0x44U,0x1555U,0x19660387U,0x98060a0U,0xb416cb20U,0x0U,0x400U,0x2U,0x0U,0x0U,0x0U,0x0U,0x0U,0x0U,0x0U,0x0U},
};
static const qcom_gcc_reg_init sun_gpu_inits[]={
	{0U,0x93a4U,0x1U,0x1U},
	{0U,0x9008U,0x1U,0x1U},
	{0U,0x9064U,0x1U,0x1U},
	{0U,0x93a8U,0x1U,0x1U},
	{0U,0x9004U,0x1U,0x1U},
	{0U,0x90ccU,0x1U,0x1U},
};
static const qcom_gcc_parent_desc sun_gpu_parents[]={
	{NULL,-1,0,0U},
	{NULL,23,-1,0U},
	{NULL,-1,0,0U},
	{NULL,23,-1,1U},
	{NULL,24,-1,2U},
	{NULL,23,-1,3U},
	{NULL,-1,1,5U},
	{NULL,-1,2,6U},
	{NULL,19,-1,0U},
	{NULL,21,-1,0U},
	{NULL,11,-1,0U},
};
static const qcom_gcc_clock_desc sun_gpu_clocks[28]={
	[0]={"gpu_cc_ahb_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x90bcU,0x1U,0x90bcU,0x0U,0x0U,0U,0U,0U,2U,0U,2U,0U,0U,0U,9U,1U},
	[2]={"gpu_cc_cx_accu_shift_clk",QCOM_CLK_BRANCH,0,0U,0x910cU,0x1U,0x910cU,0x0U,0x0U,0U,0U,0U,128U,0U,2U,0U,0U,0U,0U,0U},
	[4]={"gpu_cc_cx_gmu_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT | QCOM_CLK_NO_DISABLE,0U,0x90d4U,0x1U,0x90d4U,0x0U,0x0U,0U,0U,0U,128U,0U,2U,0U,0U,0U,10U,1U},
	[6]={"gpu_cc_cxo_clk",QCOM_CLK_BRANCH,0,0U,0x90e4U,0x1U,0x90e4U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,0U,0U},
	[7]={"gpu_cc_demet_clk",QCOM_CLK_BRANCH,0,0U,0x9010U,0x1U,0x9010U,0x0U,0x0U,0U,0U,0U,128U,0U,2U,0U,0U,0U,0U,0U},
	[8]={"gpu_cc_dpm_clk",QCOM_CLK_BRANCH,0,0U,0x9110U,0x1U,0x9110U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,0U,0U},
	[10]={"gpu_cc_freq_measure_clk",QCOM_CLK_BRANCH,0,0U,0x900cU,0x1U,0x900cU,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,0U,0U},
	[11]={"gpu_cc_gmu_clk_src",QCOM_CLK_RCG2,QCOM_CLK_RATE_PARENT | QCOM_CLK_RCG_SHARED,0U,0x9318U,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,0U,4U,2U,6U},
	[12]={"gpu_cc_gx_accu_shift_clk",QCOM_CLK_BRANCH,0,0U,0x9070U,0x1U,0x9070U,0x0U,0x0U,0U,0U,0U,128U,0U,2U,0U,0U,0U,0U,0U},
	[15]={"gpu_cc_gx_gmu_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x9060U,0x1U,0x9060U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,10U,1U},
	[17]={"gpu_cc_hlos1_vote_gpu_smmu_clk",QCOM_CLK_BRANCH,0,0U,0x7000U,0x1U,0x7000U,0x0U,0x0U,0U,0U,0U,128U,0U,2U,0U,0U,0U,0U,0U},
	[18]={"gpu_cc_hub_aon_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT | QCOM_CLK_NO_DISABLE,0U,0x93e8U,0x1U,0x93e8U,0x0U,0x0U,0U,0U,0U,128U,0U,2U,0U,0U,0U,8U,1U},
	[19]={"gpu_cc_hub_clk_src",QCOM_CLK_RCG2,QCOM_CLK_RATE_PARENT | QCOM_CLK_RCG_SHARED,0U,0x93ecU,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,4U,3U,2U,6U},
	[20]={"gpu_cc_hub_cx_int_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT | QCOM_CLK_NO_DISABLE,0U,0x90e8U,0x1U,0x90e8U,0x0U,0x0U,0U,0U,0U,128U,0U,2U,0U,0U,0U,8U,1U},
	[21]={"gpu_cc_hub_div_clk_src",QCOM_CLK_DIV_RO,QCOM_CLK_RATE_PARENT,0U,0x942cU,0x0U,0x0U,0x0U,0x0U,0U,4U,0U,0U,0U,0U,0U,0U,0U,8U,1U},
	[22]={"gpu_cc_memnoc_gfx_clk",QCOM_CLK_BRANCH,0,0U,0x90f4U,0x1U,0x90f4U,0x0U,0x0U,0U,0U,0U,128U,0U,2U,0U,0U,0U,0U,0U},
	[23]={"gpu_cc_pll0",QCOM_CLK_PLL,0,0U,0x0U,0x0U,0x0U,0x0U,0x0U,4U,16U,0U,0U,0U,0U,0U,0U,0U,0U,1U},
	[24]={"gpu_cc_pll0_out_even",QCOM_CLK_PLL_POSTDIV,QCOM_CLK_RATE_PARENT,0U,0x18U,0x0U,0x0U,0x0U,0x0U,10U,4U,0U,0U,0U,0U,0U,0U,1U,1U,1U},
};
static const qcom_gcc_reset_desc sun_gpu_resets[7]={
	[0]={0x93a0U,0U,0x0U,1U,0U,true},
	[1]={0x907cU,0U,0x0U,1U,0U,true},
	[2]={0x93e4U,0U,0x0U,1U,0U,true},
	[4]={0x9314U,0U,0x0U,1U,0U,true},
	[5]={0x905cU,0U,0x0U,1U,0U,true},
	[6]={0x9000U,0U,0x0U,1U,0U,true},
};
/* The SMMU and GMU domains only hold the CX GDSC they share, as downstream's do-nothing domains. */
static const qcom_gcc_gdsc_desc sun_gpu_gdscs[3]={
	[0]={"gpu_cc_cx_gdsc",0x9080U,0x0U,0x0U,0x9094U,0x0U,NULL,QCOM_GDSC_RETAIN_FF | QCOM_GDSC_VOTABLE,0U,5U,2U,2U,8U,-1,0U,0U,0U,0U,false},
	[1]={"gpu_cc_cx_smmu_gdsc",0x9080U,0x0U,0x0U,0x9094U,0x0U,NULL,QCOM_GDSC_RETAIN_FF | QCOM_GDSC_VOTABLE,0U,5U,2U,2U,8U,0,0U,0U,0U,0U,true},
	[2]={"gpu_cc_cx_gmu_gdsc",0x9080U,0x0U,0x0U,0x9094U,0x0U,NULL,QCOM_GDSC_RETAIN_FF | QCOM_GDSC_VOTABLE,0U,5U,2U,2U,8U,0,0U,0U,0U,0U,true},
};
static const qcom_gcc_profile sun_gpu_profile={"qcom,sun-gpucc",sun_gpu_clocks,28U,sun_gpu_parents,ARRAY_SIZE(sun_gpu_parents),
	sun_gpu_rates,ARRAY_SIZE(sun_gpu_rates),sun_gpu_dividers,ARRAY_SIZE(sun_gpu_dividers),sun_gpu_resets,7U,sun_gpu_gdscs,3U,
	NULL,0U,NULL,0U,sun_gpu_pll_configs,ARRAY_SIZE(sun_gpu_pll_configs),sun_gpu_inits,ARRAY_SIZE(sun_gpu_inits),1U,false};

#endif
