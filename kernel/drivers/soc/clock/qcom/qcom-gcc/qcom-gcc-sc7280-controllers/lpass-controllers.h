#ifndef KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_GCC_SC7280_CONTROLLERS_LPASS_CONTROLLERS_H
#define KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_GCC_SC7280_CONTROLLERS_LPASS_CONTROLLERS_H
#include "camera-display-lpass-data.h"
static const qcom_gcc_clock_desc sc7280_lpass_audio_clocks[16]={
	[0]={"lpass_audio_cc_pll",QCOM_CLK_PLL,0,0U,0x0U,0x0U,0x0U,0x0U,0x0U,3U,16U,0U,0U,0U,0U,0U,0U,0U,15U,1U},
	[1]={"lpass_audio_cc_pll_out_aux2",QCOM_CLK_PLL_POSTDIV,0,0U,0xcU,0x0U,0x0U,0x0U,0x0U,8U,2U,0U,0U,0U,0U,0U,0U,1U,16U,1U},
	[2]={"lpass_audio_cc_pll_out_aux2_div_clk_src",QCOM_CLK_DIV_RO,QCOM_CLK_RATE_PARENT,0U,0x48U,0x0U,0x0U,0x0U,0x0U,0U,4U,0U,0U,0U,0U,0U,0U,0U,17U,1U},
	[3]={"lpass_audio_cc_pll_out_main_div_clk_src",QCOM_CLK_DIV_RO,QCOM_CLK_RATE_PARENT,0U,0x3cU,0x0U,0x0U,0x0U,0x0U,0U,4U,0U,0U,0U,0U,0U,0U,0U,18U,1U},
	[4]={"lpass_audio_cc_cdiv_rx_mclk_div_clk_src",QCOM_CLK_DIV_RO,QCOM_CLK_RATE_PARENT,0U,0x240d0U,0x0U,0x0U,0x0U,0x0U,0U,4U,0U,0U,0U,0U,0U,0U,0U,0U,1U},
	[5]={"lpass_audio_cc_codec_mem0_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x1e004U,0x1U,0x1e004U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,1U,1U},
	[6]={"lpass_audio_cc_codec_mem1_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x1e008U,0x1U,0x1e008U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,2U,1U},
	[7]={"lpass_audio_cc_codec_mem2_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x1e00cU,0x1U,0x1e00cU,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,3U,1U},
	[8]={"lpass_audio_cc_codec_mem_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x1e000U,0x1U,0x1e000U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,4U,1U},
	[9]={"lpass_audio_cc_ext_mclk0_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x20018U,0x1U,0x20018U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,5U,1U},
	[10]={"lpass_audio_cc_ext_mclk0_clk_src",QCOM_CLK_RCG2,0,0U,0x20004U,0x0U,0x0U,0x0U,0x0U,8U,5U,0U,0U,0U,0U,0U,0U,21U,6U,4U},
	[11]={"lpass_audio_cc_ext_mclk1_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x21018U,0x1U,0x21018U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,10U,1U},
	[12]={"lpass_audio_cc_ext_mclk1_clk_src",QCOM_CLK_RCG2,0,0U,0x21004U,0x0U,0x0U,0x0U,0x0U,8U,5U,0U,0U,0U,0U,0U,21U,21U,11U,4U},
	[13]={"lpass_audio_cc_rx_mclk_2x_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x240ccU,0x1U,0x240ccU,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,19U,1U},
	[14]={"lpass_audio_cc_rx_mclk_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x240d4U,0x1U,0x240d4U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,20U,1U},
	[15]={"lpass_audio_cc_rx_mclk_clk_src",QCOM_CLK_RCG2,0,0U,0x24004U,0x0U,0x0U,0x0U,0x0U,8U,5U,0U,0U,0U,0U,0U,42U,21U,21U,4U},
};
static const qcom_gcc_reset_desc sc7280_lpass_audio_resets[3]={
	[0]={0xa0U,1U,0x0U,1U,1U,true},
	[1]={0xa8U,1U,0x0U,1U,1U,true},
	[2]={0xb0U,1U,0x0U,1U,1U,true},
};
static const qcom_gcc_gdsc_desc sc7280_lpass_audio_gdscs[1]={
};
static const uint32_t sc7280_lpass_audio_gdsc_cxcs[]={
	0U,
};
static const uint16_t sc7280_lpass_audio_gdsc_resets[]={
	0U,
};
static const qcom_gcc_profile sc7280_lpass_audio_profile={"qcom,sc7280-lpassaudiocc",sc7280_lpass_audio_clocks,16U,
	sc7280_lpass_audio_parents,25U,sc7280_lpass_audio_rates,ARRAY_SIZE(sc7280_lpass_audio_rates),sc7280_lpass_audio_dividers,
	ARRAY_SIZE(sc7280_lpass_audio_dividers),sc7280_lpass_audio_resets,3U,sc7280_lpass_audio_gdscs,0U,sc7280_lpass_audio_gdsc_cxcs,0U,
	sc7280_lpass_audio_gdsc_resets,0U,sc7280_lpass_audio_pll_configs,1U,sc7280_lpass_audio_inits,2U,2U,false};

static const qcom_gcc_rate qcm6490_lpass_audio_rates[]={
	{0},
};
static const qcom_gcc_divider qcm6490_lpass_audio_dividers[]={
	{0},
};
static const qcom_gcc_parent_desc qcm6490_lpass_audio_parents[]={
	{0},
};
static const qcom_gcc_clock_desc qcm6490_lpass_audio_clocks[1]={
};
static const qcom_gcc_reset_desc qcm6490_lpass_audio_resets[3]={
	[0]={0xa0U,1U,0x0U,1U,1U,true},
	[1]={0xa8U,1U,0x0U,1U,1U,true},
	[2]={0xb0U,1U,0x0U,1U,1U,true},
};
static const qcom_gcc_gdsc_desc qcm6490_lpass_audio_gdscs[1]={
};
static const uint32_t qcm6490_lpass_audio_gdsc_cxcs[]={
	0U,
};
static const uint16_t qcm6490_lpass_audio_gdsc_resets[]={
	0U,
};
static const qcom_gcc_profile qcm6490_lpass_audio_profile={"qcom,qcm6490-lpassaudiocc",qcm6490_lpass_audio_clocks,0U,
	qcm6490_lpass_audio_parents,0U,qcm6490_lpass_audio_rates,ARRAY_SIZE(qcm6490_lpass_audio_rates),qcm6490_lpass_audio_dividers,
	ARRAY_SIZE(qcm6490_lpass_audio_dividers),qcm6490_lpass_audio_resets,3U,qcm6490_lpass_audio_gdscs,0U,qcm6490_lpass_audio_gdsc_cxcs,0U,
	qcm6490_lpass_audio_gdsc_resets,0U,NULL,0U,NULL,0U,2U,false};

static const qcom_gcc_rate sc7280_lpass_aon_rates[]={
	{38400000U,4U,15U,0U,0U},
	{76800000U,4U,7U,0U,0U},
	{153600000U,4U,3U,0U,0U},
	{19200000U,0U,1U,0U,0U},
	{24576000U,1U,9U,0U,0U},
};
static const qcom_gcc_divider sc7280_lpass_aon_dividers[]={
	{1U,2U},
	{5U,5U},
};
static const qcom_gcc_pll_config sc7280_lpass_aon_pll_configs[]={
	{0U,2U,0x0U,0x20U,0x0U,0x0U,0x20485699U,0x2261U,0x329a299cU,0x0U,0x5100U,0x805U,0x0U,0x0U,0x0U,0x0U,0x0U,0x0U,0x0U,0x0U},
};
static const qcom_gcc_parent_desc sc7280_lpass_aon_parents[]={
	{NULL,6,-1,0U},
	{NULL,6,-1,0U},
	{NULL,9,-1,0U},
	{NULL,-1,0,0U},
	{NULL,1,-1,4U},
	{NULL,-1,0,0U},
	{NULL,0,-1,0U},
	{NULL,0,-1,0U},
	{NULL,0,-1,0U},
	{NULL,9,-1,0U},
	{NULL,5,-1,0U},
	{NULL,-1,0,0U},
	{NULL,3,-1,1U},
	{"lpass_audio_cc_pll_out_main_div_clk_src",-1,-1,6U},
};
static const qcom_gcc_clock_desc sc7280_lpass_aon_clocks[11]={
	[0]={"lpass_aon_cc_pll",QCOM_CLK_PLL,0,0U,0x0U,0x0U,0x0U,0x0U,0x0U,2U,16U,0U,0U,0U,0U,0U,0U,0U,5U,1U},
	[1]={"lpass_aon_cc_pll_out_even",QCOM_CLK_PLL_POSTDIV,0,0U,0xcU,0x0U,0x0U,0x0U,0x0U,8U,4U,0U,0U,0U,0U,0U,0U,1U,6U,1U},
	[2]={"lpass_aon_cc_pll_out_main_cdiv_div_clk_src",QCOM_CLK_DIV_RO,QCOM_CLK_RATE_PARENT,0U,0x80U,0x0U,0x0U,0x0U,0x0U,0U,4U,0U,0U,0U,0U,0U,0U,0U,7U,1U},
	[3]={"lpass_aon_cc_pll_out_odd",QCOM_CLK_PLL_POSTDIV,0,0U,0xcU,0x0U,0x0U,0x0U,0x0U,12U,4U,0U,0U,0U,0U,0U,1U,1U,8U,1U},
	[4]={"lpass_aon_cc_audio_hm_h_clk",QCOM_CLK_BRANCH,QCOM_CLK_NO_DISABLE|QCOM_CLK_RATE_PARENT,0U,0x9014U,0x1U,0x9014U,0x0U,0x0U,0U,
		0U,0U,0U,0U,2U,0U,0U,0U,0U,1U},
	[5]={"lpass_aon_cc_cdiv_tx_mclk_div_clk_src",QCOM_CLK_DIV_RO,QCOM_CLK_RATE_PARENT,0U,0x13010U,0x0U,0x0U,0x0U,0x0U,0U,4U,0U,0U,0U,0U,0U,0U,0U,2U,1U},
	[6]={"lpass_aon_cc_main_rcg_clk_src",QCOM_CLK_RCG2,QCOM_CLK_RCG_SHARED,0U,0x1000U,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,0U,3U,3U,2U},
	[7]={"lpass_aon_cc_tx_mclk_2x_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x1300cU,0x1U,0x1300cU,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,9U,1U},
	[8]={"lpass_aon_cc_tx_mclk_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x13014U,0x1U,0x13014U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,10U,1U},
	[9]={"lpass_aon_cc_tx_mclk_rcg_clk_src",QCOM_CLK_RCG2,0,0U,0x13004U,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,3U,2U,11U,3U},
	[10]={"lpass_aon_cc_va_mem0_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x9028U,0x1U,0x9028U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,1U,1U},
};
static const qcom_gcc_reset_desc sc7280_lpass_aon_resets[1]={
};
static const qcom_gcc_gdsc_desc sc7280_lpass_aon_gdscs[1]={
	[0]={"lpass_aon_cc_lpass_audio_hm_gdsc",0x9090U,0x0U,0x0U,0x0U,0x0U,NULL,QCOM_GDSC_RETAIN_FF,0U,5U,0U,0U,0U,-1,0U,0U,0U,0U,false},
};
static const uint32_t sc7280_lpass_aon_gdsc_cxcs[]={
	0U,
};
static const uint16_t sc7280_lpass_aon_gdsc_resets[]={
	0U,
};
static const qcom_gcc_profile sc7280_lpass_aon_profile={"qcom,sc7280-lpassaoncc",sc7280_lpass_aon_clocks,11U,sc7280_lpass_aon_parents,14U,
	sc7280_lpass_aon_rates,ARRAY_SIZE(sc7280_lpass_aon_rates),sc7280_lpass_aon_dividers,ARRAY_SIZE(sc7280_lpass_aon_dividers),
	sc7280_lpass_aon_resets,0U,sc7280_lpass_aon_gdscs,1U,sc7280_lpass_aon_gdsc_cxcs,0U,sc7280_lpass_aon_gdsc_resets,0U,
	sc7280_lpass_aon_pll_configs,1U,NULL,0U,1U,false};

static const qcom_gcc_rate sc7280_lpass_core_rates[]={
	{19200000U,0U,1U,0U,0U},
	{51200000U,2U,11U,0U,0U},
	{102400000U,2U,5U,0U,0U},
	{204800000U,1U,5U,0U,0U},
	{256000U,5U,29U,1U,32U},
	{512000U,5U,29U,1U,16U},
	{768000U,5U,19U,1U,16U},
	{1024000U,5U,29U,1U,8U},
	{1536000U,5U,19U,1U,8U},
	{2048000U,5U,29U,1U,4U},
	{3072000U,5U,19U,1U,4U},
	{4096000U,5U,29U,1U,2U},
	{6144000U,5U,19U,1U,2U},
	{8192000U,5U,29U,0U,0U},
	{9600000U,0U,3U,0U,0U},
	{12288000U,5U,19U,0U,0U},
	{19200000U,0U,1U,0U,0U},
	{24576000U,5U,9U,0U,0U},
	{256000U,5U,29U,1U,32U},
	{512000U,5U,29U,1U,16U},
	{768000U,5U,19U,1U,16U},
	{1024000U,5U,29U,1U,8U},
	{1536000U,5U,19U,1U,8U},
	{2048000U,5U,29U,1U,4U},
	{3072000U,5U,19U,1U,4U},
	{4096000U,5U,29U,1U,2U},
	{6144000U,5U,19U,1U,2U},
	{8192000U,5U,29U,0U,0U},
	{9600000U,0U,3U,0U,0U},
	{12288000U,5U,19U,0U,0U},
	{19200000U,0U,1U,0U,0U},
	{24576000U,5U,9U,0U,0U},
	{256000U,5U,29U,1U,32U},
	{512000U,5U,29U,1U,16U},
	{768000U,5U,19U,1U,16U},
	{1024000U,5U,29U,1U,8U},
	{1536000U,5U,19U,1U,8U},
	{2048000U,5U,29U,1U,4U},
	{3072000U,5U,19U,1U,4U},
	{4096000U,5U,29U,1U,2U},
	{6144000U,5U,19U,1U,2U},
	{8192000U,5U,29U,0U,0U},
	{9600000U,0U,3U,0U,0U},
	{12288000U,5U,19U,0U,0U},
	{19200000U,0U,1U,0U,0U},
	{24576000U,5U,9U,0U,0U},
};
static const qcom_gcc_divider sc7280_lpass_core_dividers[]={
	{5U,5U},
};
static const qcom_gcc_pll_config sc7280_lpass_core_pll_configs[]={
	{0U,2U,0x1000U,0x20U,0x0U,0x0U,0x20485699U,0x2261U,0xb2923bbcU,0x0U,0x5100U,0x50805U,0x0U,0x0U,0x0U,0x0U,0x0U,0x0U,0x0U,0x0U},
};
static const qcom_gcc_parent_desc sc7280_lpass_core_parents[]={
	{NULL,4,-1,0U},
	{NULL,-1,1,0U},
	{NULL,0,-1,1U},
	{NULL,1,-1,2U},
	{NULL,-1,0,0U},
	{NULL,0,-1,0U},
	{NULL,0,-1,0U},
	{NULL,-1,0,0U},
	{NULL,2,-1,5U},
	{NULL,5,-1,0U},
	{NULL,-1,0,0U},
	{NULL,2,-1,5U},
	{NULL,7,-1,0U},
	{NULL,4,-1,0U},
	{NULL,4,-1,0U},
	{NULL,4,-1,0U},
	{NULL,13,-1,0U},
	{NULL,-1,0,0U},
	{NULL,2,-1,5U},
};
static const qcom_gcc_clock_desc sc7280_lpass_core_clocks[14]={
	[0]={"lpass_core_cc_dig_pll",QCOM_CLK_PLL,0,0U,0x1000U,0x0U,0x0U,0x0U,0x0U,2U,16U,0U,0U,0U,0U,0U,0U,0U,4U,1U},
	[1]={"lpass_core_cc_dig_pll_out_main_div_clk_src",QCOM_CLK_DIV_RO,QCOM_CLK_RATE_PARENT,0U,0x1054U,0x0U,0x0U,0x0U,0x0U,0U,4U,0U,0U,0U,0U,0U,0U,0U,5U,1U},
	[2]={"lpass_core_cc_dig_pll_out_odd",QCOM_CLK_PLL_POSTDIV,QCOM_CLK_RATE_PARENT,0U,0x100cU,0x0U,0x0U,0x0U,0x0U,12U,4U,0U,0U,0U,0U,0U,0U,1U,6U,1U},
	[3]={"lpass_core_cc_core_clk",QCOM_CLK_BRANCH,QCOM_CLK_NO_DISABLE|QCOM_CLK_RATE_PARENT,0U,0x1f000U,0x1U,0x1f000U,0x1f000U,0x0U,0U,
		0U,0U,128U,1U,2U,0U,0U,0U,0U,1U},
	[4]={"lpass_core_cc_core_clk_src",QCOM_CLK_RCG2,QCOM_CLK_RCG_SHARED,0U,0x1d000U,0x0U,0x0U,0x0U,0x0U,8U,5U,0U,0U,0U,0U,0U,0U,4U,1U,3U},
	[5]={"lpass_core_cc_ext_if0_clk_src",QCOM_CLK_RCG2,0,0U,0x10000U,0x0U,0x0U,0x0U,0x0U,16U,5U,0U,0U,0U,0U,0U,4U,14U,7U,2U},
	[6]={"lpass_core_cc_ext_if0_ibit_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x10018U,0x1U,0x10018U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,9U,1U},
	[7]={"lpass_core_cc_ext_if1_clk_src",QCOM_CLK_RCG2,0,0U,0x11000U,0x0U,0x0U,0x0U,0x0U,16U,5U,0U,0U,0U,0U,0U,18U,14U,10U,2U},
	[8]={"lpass_core_cc_ext_if1_ibit_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x11018U,0x1U,0x11018U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,12U,1U},
	[9]={"lpass_core_cc_lpm_core_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x1e000U,0x1U,0x1e000U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,13U,1U},
	[10]={"lpass_core_cc_lpm_mem0_core_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x1e004U,0x1U,0x1e004U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,14U,1U},
	[11]={"lpass_core_cc_sysnoc_mport_core_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x23000U,0x1U,0x23000U,0x23000U,0x0U,0U,0U,0U,128U,1U,2U,0U,0U,0U,15U,1U},
	[12]={"lpass_core_cc_ext_mclk0_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x20014U,0x1U,0x20014U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,16U,1U},
	[13]={"lpass_core_cc_ext_mclk0_clk_src",QCOM_CLK_RCG2,0,0U,0x20000U,0x0U,0x0U,0x0U,0x0U,8U,5U,0U,0U,0U,0U,0U,32U,14U,17U,2U},
};
static const qcom_gcc_reset_desc sc7280_lpass_core_resets[1]={
};
static const qcom_gcc_gdsc_desc sc7280_lpass_core_gdscs[1]={
};
static const uint32_t sc7280_lpass_core_gdsc_cxcs[]={
	0U,
};
static const uint16_t sc7280_lpass_core_gdsc_resets[]={
	0U,
};
static const qcom_gcc_profile sc7280_lpass_core_profile={"qcom,sc7280-lpasscorecc",sc7280_lpass_core_clocks,14U,
	sc7280_lpass_core_parents,19U,sc7280_lpass_core_rates,ARRAY_SIZE(sc7280_lpass_core_rates),sc7280_lpass_core_dividers,
	ARRAY_SIZE(sc7280_lpass_core_dividers),sc7280_lpass_core_resets,0U,sc7280_lpass_core_gdscs,0U,sc7280_lpass_core_gdsc_cxcs,0U,
	sc7280_lpass_core_gdsc_resets,0U,sc7280_lpass_core_pll_configs,1U,NULL,0U,1U,false};

static const qcom_gcc_rate sc7280_lpass_hm_rates[]={
	{0},
};
static const qcom_gcc_divider sc7280_lpass_hm_dividers[]={
	{0},
};
static const qcom_gcc_parent_desc sc7280_lpass_hm_parents[]={
	{0},
};
static const qcom_gcc_clock_desc sc7280_lpass_hm_clocks[1]={
};
static const qcom_gcc_reset_desc sc7280_lpass_hm_resets[1]={
};
static const qcom_gcc_gdsc_desc sc7280_lpass_hm_gdscs[1]={
	[0]={"lpass_core_cc_lpass_core_hm_gdsc",0x0U,0x0U,0x0U,0x0U,0x0U,NULL,QCOM_GDSC_RETAIN_FF,0U,5U,0U,0U,0U,-1,0U,0U,0U,0U,false},
};
static const uint32_t sc7280_lpass_hm_gdsc_cxcs[]={
	0U,
};
static const uint16_t sc7280_lpass_hm_gdsc_resets[]={
	0U,
};
static const qcom_gcc_profile sc7280_lpass_hm_profile={"qcom,sc7280-lpasshm",sc7280_lpass_hm_clocks,0U,sc7280_lpass_hm_parents,0U,
	sc7280_lpass_hm_rates,ARRAY_SIZE(sc7280_lpass_hm_rates),sc7280_lpass_hm_dividers,ARRAY_SIZE(sc7280_lpass_hm_dividers),
	sc7280_lpass_hm_resets,0U,sc7280_lpass_hm_gdscs,1U,sc7280_lpass_hm_gdsc_cxcs,0U,sc7280_lpass_hm_gdsc_resets,0U,NULL,0U,NULL,0U,1U,false};
#endif
