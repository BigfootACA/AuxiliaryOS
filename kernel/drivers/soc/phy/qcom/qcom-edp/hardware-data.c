// SPDX-License-Identifier: GPL-2.0
/* Qualcomm standalone DisplayPort/eDP QMP PHY, adapted from Linux mainline. */

#include"qcom-edp.h"
#include"../headers/phy-qcom-qmp-qserdes-com-v4.h"
#include"../headers/phy-qcom-qmp-qserdes-com-v6.h"
#include"../headers/phy-qcom-qmp-qserdes-dp-com-v8.h"

static const uint8_t dp_swing_low[4][4]={
	{0x07,0x0f,0x16,0x1f},{0x11,0x1e,0x1f,0xff},
	{0x16,0x1f,0xff,0xff},{0x1f,0xff,0xff,0xff},
};
static const uint8_t dp_pre_low[4][4]={
	{0x00,0x0e,0x15,0x1a},{0x00,0x0e,0x15,0xff},
	{0x00,0x0e,0xff,0xff},{0x04,0xff,0xff,0xff},
};
static const uint8_t dp_pre_low_v8[4][4]={
	{0x00,0x0e,0x15,0x1a},{0x00,0x0e,0x15,0xff},
	{0x00,0x0e,0xff,0xff},{0x00,0xff,0xff,0xff},
};
static const uint8_t dp_swing_high[4][4]={
	{0x02,0x12,0x16,0x1a},{0x09,0x19,0x1f,0xff},
	{0x10,0x1f,0xff,0xff},{0x1f,0xff,0xff,0xff},
};
static const uint8_t dp_pre_high[4][4]={
	{0x00,0x0c,0x15,0x1b},{0x02,0x0e,0x16,0xff},
	{0x02,0x11,0xff,0xff},{0x04,0xff,0xff,0xff},
};
static const uint8_t dp_swing_high_v2[4][4]={
	{0x27,0x2f,0x36,0xff},{0x31,0x3e,0x3f,0xff},
	{0x3a,0x3f,0xff,0xff},{0xff,0xff,0xff,0xff},
};
static const uint8_t dp_pre_high_v2[4][4]={
	{0x20,0x2e,0x35,0xff},{0x20,0x2e,0x35,0xff},
	{0x20,0x2e,0xff,0xff},{0xff,0xff,0xff,0xff},
};
static const uint8_t edp_swing_low[4][4]={
	{0x07,0x0f,0x16,0x1f},{0x0d,0x16,0x1e,0xff},
	{0x11,0x1b,0xff,0xff},{0x16,0xff,0xff,0xff},
};
static const uint8_t edp_pre_low[4][4]={
	{0x05,0x11,0x17,0x1d},{0x05,0x11,0x18,0xff},
	{0x06,0x11,0xff,0xff},{0x00,0xff,0xff,0xff},
};
static const uint8_t edp_pre_low_v2[4][4]={
	{0x05,0x12,0x17,0x1d},{0x05,0x11,0x18,0xff},
	{0x06,0x11,0xff,0xff},{0x00,0xff,0xff,0xff},
};
static const uint8_t edp_swing_high[4][4]={
	{0x0b,0x11,0x17,0x1c},{0x10,0x19,0x1f,0xff},
	{0x19,0x1f,0xff,0xff},{0x1f,0xff,0xff,0xff},
};
static const uint8_t edp_swing_high_v3[4][4]={
	{0x06,0x11,0x16,0x1b},{0x0b,0x19,0x1f,0xff},
	{0x18,0x1f,0xff,0xff},{0x1f,0xff,0xff,0xff},
};
static const uint8_t edp_pre_high[4][4]={
	{0x0c,0x15,0x19,0x1e},{0x0b,0x15,0x19,0xff},
	{0x0e,0x14,0xff,0xff},{0x0d,0xff,0xff,0xff},
};
static const uint8_t edp_pre_high_v2[4][4]={
	{0x0c,0x15,0x19,0x1e},{0x08,0x15,0x19,0xff},
	{0x0e,0x14,0xff,0xff},{0x0d,0xff,0xff,0xff},
};
static const uint8_t edp_pre_high_v3[4][4]={
	{0x0c,0x15,0x19,0x1e},{0x09,0x14,0x19,0xff},
	{0x0f,0x14,0xff,0xff},{0x0d,0xff,0xff,0xff},
};

static const qcom_edp_swing_cfg dp_swing_default={
	.swing_low=dp_swing_low,
	.swing_high=dp_swing_high,
	.pre_low=dp_pre_low,
	.pre_high=dp_pre_high,
};
static const qcom_edp_swing_cfg dp_swing_v8={
	.swing_low=dp_swing_low,
	.swing_high=dp_swing_high,
	.pre_low=dp_pre_low_v8,
	.pre_high=dp_pre_high,
};
static const qcom_edp_swing_cfg dp_swing_v2={
	.swing_low=dp_swing_high_v2,
	.swing_high=dp_swing_high_v2,
	.pre_low=dp_pre_high_v2,
	.pre_high=dp_pre_high_v2,
};
static const qcom_edp_swing_cfg edp_swing_default={
	.swing_low=edp_swing_low,
	.swing_high=edp_swing_high,
	.pre_low=edp_pre_low,
	.pre_high=edp_pre_high,
};
static const qcom_edp_swing_cfg edp_swing_v2={
	.swing_low=edp_swing_low,
	.swing_high=edp_swing_high,
	.pre_low=edp_pre_low_v2,
	.pre_high=edp_pre_high_v2,
};
static const qcom_edp_swing_cfg edp_swing_v3={
	.swing_low=edp_swing_low,
	.swing_high=edp_swing_high_v3,
	.pre_low=edp_pre_low,
	.pre_high=edp_pre_high_v3,
};

static const uint8_t aux_cfg_v4[EDP_AUX_CFG_COUNT]={
	0x00,0x13,0x24,0x00,0x0a,0x26,0x0a,0x03,0x37,0x03,0x02,0x02,0x00,
};
static const uint8_t aux_cfg_v5[EDP_AUX_CFG_COUNT]={
	0x00,0x13,0xa4,0x00,0x0a,0x26,0x0a,0x03,0x37,0x03,0x02,0x02,0x00,
};
static const uint8_t aux_cfg_v8[EDP_AUX_CFG_COUNT]={
	0x00,0x00,0xa0,0x00,0x0a,0x26,0x0a,0x03,0x37,0x03,0x02,0x02,0x04,
};
static const uint8_t vco_div_v4[4]={0x01,0x01,0x02,0x00};
static const uint8_t vco_div_v8[4]={0x00,0x00,0x02,0x01};

static const qcom_edp_pll_regs pll_regs_v4={
	.hsclk_sel=QSERDES_V4_COM_HSCLK_SEL,
	.code1=QSERDES_V4_COM_BIN_VCOCAL_CMP_CODE1_MODE0,
	.code2=QSERDES_V4_COM_BIN_VCOCAL_CMP_CODE2_MODE0,
	.ssc_step1=QSERDES_V4_COM_SSC_STEP_SIZE1_MODE0,
	.ssc_step2=QSERDES_V4_COM_SSC_STEP_SIZE2_MODE0,
	.cp_ctrl=QSERDES_V4_COM_CP_CTRL_MODE0,
	.pll_rctrl=QSERDES_V4_COM_PLL_RCTRL_MODE0,
	.pll_cctrl=QSERDES_V4_COM_PLL_CCTRL_MODE0,
	.core_div=QSERDES_V4_COM_CORECLK_DIV_MODE0,
	.lock1=QSERDES_V4_COM_LOCK_CMP1_MODE0,
	.lock2=QSERDES_V4_COM_LOCK_CMP2_MODE0,
	.dec_start=QSERDES_V4_COM_DEC_START_MODE0,
	.frac1=QSERDES_V4_COM_DIV_FRAC_START1_MODE0,
	.frac2=QSERDES_V4_COM_DIV_FRAC_START2_MODE0,
	.frac3=QSERDES_V4_COM_DIV_FRAC_START3_MODE0,
	.integ0=QSERDES_V4_COM_INTEGLOOP_GAIN0_MODE0,
	.integ1=QSERDES_V4_COM_INTEGLOOP_GAIN1_MODE0,
	.tune1=QSERDES_V4_COM_VCO_TUNE1_MODE0,
	.tune2=QSERDES_V4_COM_VCO_TUNE2_MODE0,
	.bg_timer=QSERDES_V4_COM_BG_TIMER,
	.ssc_center=QSERDES_V4_COM_SSC_EN_CENTER,
	.ssc_adj1=QSERDES_V4_COM_SSC_ADJ_PER1,
	.ssc_per1=QSERDES_V4_COM_SSC_PER1,
	.ssc_per2=QSERDES_V4_COM_SSC_PER2,
	.bias=QSERDES_V4_COM_BIAS_EN_CLKBUFLR_EN,
	.clk_enable=QSERDES_V4_COM_CLK_ENABLE1,
	.sys_clk_ctrl=QSERDES_V4_COM_SYS_CLK_CTRL,
	.sysclk_buf=QSERDES_V4_COM_SYSCLK_BUF_ENABLE,
	.pll_ivco=QSERDES_V4_COM_PLL_IVCO,
	.sysclk_en=QSERDES_V4_COM_SYSCLK_EN_SEL,
	.reset_sm=QSERDES_V4_COM_RESETSM_CNTRL,
	.lock_cmp_en=QSERDES_V4_COM_LOCK_CMP_EN,
	.vco_tune_ctrl=QSERDES_V4_COM_VCO_TUNE_CTRL,
	.vco_tune_map=QSERDES_V4_COM_VCO_TUNE_MAP,
	.clk_select=QSERDES_V4_COM_CLK_SELECT,
	.core_clk_en=QSERDES_V4_COM_CORE_CLK_EN,
	.cmn_config=QSERDES_V4_COM_CMN_CONFIG,
	.svs_clk_sel=QSERDES_V4_COM_SVS_MODE_CLK_SEL,
	.cmn_status=QSERDES_V4_COM_CMN_STATUS,
	.ready_status=QSERDES_V4_COM_C_READY_STATUS,
};

static const qcom_edp_pll_regs pll_regs_v6={
	.hsclk_sel=QSERDES_V6_COM_HSCLK_SEL_1,
	.code1=QSERDES_V6_COM_BIN_VCOCAL_CMP_CODE1_MODE0,
	.code2=QSERDES_V6_COM_BIN_VCOCAL_CMP_CODE2_MODE0,
	.ssc_step1=QSERDES_V6_COM_SSC_STEP_SIZE1_MODE0,
	.ssc_step2=QSERDES_V6_COM_SSC_STEP_SIZE2_MODE0,
	.cp_ctrl=QSERDES_V6_COM_CP_CTRL_MODE0,
	.pll_rctrl=QSERDES_V6_COM_PLL_RCTRL_MODE0,
	.pll_cctrl=QSERDES_V6_COM_PLL_CCTRL_MODE0,
	.core_div=QSERDES_V6_COM_PLL_CORE_CLK_DIV_MODE0,
	.lock1=QSERDES_V6_COM_LOCK_CMP1_MODE0,
	.lock2=QSERDES_V6_COM_LOCK_CMP2_MODE0,
	.dec_start=QSERDES_V6_COM_DEC_START_MODE0,
	.frac1=QSERDES_V6_COM_DIV_FRAC_START1_MODE0,
	.frac2=QSERDES_V6_COM_DIV_FRAC_START2_MODE0,
	.frac3=QSERDES_V6_COM_DIV_FRAC_START3_MODE0,
	.integ0=QSERDES_V6_COM_INTEGLOOP_GAIN0_MODE0,
	.integ1=QSERDES_V6_COM_INTEGLOOP_GAIN1_MODE0,
	.tune1=QSERDES_V6_COM_VCO_TUNE1_MODE0,
	.tune2=QSERDES_V6_COM_VCO_TUNE2_MODE0,
	.bg_timer=QSERDES_V6_COM_BG_TIMER,
	.ssc_center=QSERDES_V6_COM_SSC_EN_CENTER,
	.ssc_adj1=QSERDES_V6_COM_SSC_ADJ_PER1,
	.ssc_per1=QSERDES_V6_COM_SSC_PER1,
	.ssc_per2=QSERDES_V6_COM_SSC_PER2,
	.bias=QSERDES_V6_COM_PLL_BIAS_EN_CLK_BUFLR_EN,
	.clk_enable=QSERDES_V6_COM_CLK_ENABLE1,
	.sys_clk_ctrl=QSERDES_V6_COM_SYS_CLK_CTRL,
	.sysclk_buf=QSERDES_V6_COM_SYSCLK_BUF_ENABLE,
	.pll_ivco=QSERDES_V6_COM_PLL_IVCO,
	.sysclk_en=QSERDES_V6_COM_SYSCLK_EN_SEL,
	.reset_sm=QSERDES_V6_COM_RESETSM_CNTRL,
	.lock_cmp_en=QSERDES_V6_COM_LOCK_CMP_EN,
	.vco_tune_ctrl=QSERDES_V6_COM_VCO_TUNE_CTRL,
	.vco_tune_map=QSERDES_V6_COM_VCO_TUNE_MAP,
	.clk_select=QSERDES_V6_COM_CLK_SELECT,
	.core_clk_en=QSERDES_V6_COM_CORE_CLK_EN,
	.cmn_config=QSERDES_V6_COM_CMN_CONFIG_1,
	.svs_clk_sel=QSERDES_V6_COM_SVS_MODE_CLK_SEL,
	.cmn_status=QSERDES_V6_COM_CMN_STATUS,
	.ready_status=QSERDES_V6_COM_C_READY_STATUS,
};

static const qcom_edp_pll_regs pll_regs_v8={
	.hsclk_sel=DP_QSERDES_V8_COM_HSCLK_SEL_1,
	.code1=DP_QSERDES_V8_COM_BIN_VCOCAL_CMP_CODE1_MODE0,
	.code2=DP_QSERDES_V8_COM_BIN_VCOCAL_CMP_CODE2_MODE0,
	.ssc_step1=DP_QSERDES_V8_COM_SSC_STEP_SIZE1_MODE0,
	.ssc_step2=DP_QSERDES_V8_COM_SSC_STEP_SIZE2_MODE0,
	.cp_ctrl=DP_QSERDES_V8_COM_CP_CTRL_MODE0,
	.pll_rctrl=DP_QSERDES_V8_COM_PLL_RCTRL_MODE0,
	.pll_cctrl=DP_QSERDES_V8_COM_PLL_CCTRL_MODE0,
	.core_div=DP_QSERDES_V8_COM_CORECLK_DIV_MODE0,
	.lock1=DP_QSERDES_V8_COM_LOCK_CMP1_MODE0,
	.lock2=DP_QSERDES_V8_COM_LOCK_CMP2_MODE0,
	.dec_start=DP_QSERDES_V8_COM_DEC_START_MODE0,
	.frac1=DP_QSERDES_V8_COM_DIV_FRAC_START1_MODE0,
	.frac2=DP_QSERDES_V8_COM_DIV_FRAC_START2_MODE0,
	.frac3=DP_QSERDES_V8_COM_DIV_FRAC_START3_MODE0,
	.integ0=DP_QSERDES_V8_COM_INTEGLOOP_GAIN0_MODE0,
	.integ1=DP_QSERDES_V8_COM_INTEGLOOP_GAIN1_MODE0,
	.tune1=DP_QSERDES_V8_COM_VCO_TUNE1_MODE0,
	.tune2=DP_QSERDES_V8_COM_VCO_TUNE2_MODE0,
	.bg_timer=DP_QSERDES_V8_COM_BG_TIMER,
	.ssc_center=DP_QSERDES_V8_COM_SSC_EN_CENTER,
	.ssc_adj1=DP_QSERDES_V8_COM_SSC_ADJ_PER1,
	.ssc_per1=DP_QSERDES_V8_COM_SSC_PER1,
	.ssc_per2=DP_QSERDES_V8_COM_SSC_PER2,
	.bias=DP_QSERDES_V8_COM_BIAS_EN_CLKBUFLR_EN,
	.clk_enable=DP_QSERDES_V8_COM_CLK_ENABLE1,
	.sys_clk_ctrl=DP_QSERDES_V8_COM_SYS_CLK_CTRL,
	.sysclk_buf=DP_QSERDES_V8_COM_SYSCLK_BUF_ENABLE,
	.pll_ivco=DP_QSERDES_V8_COM_PLL_IVCO,
	.sysclk_en=DP_QSERDES_V8_COM_SYSCLK_EN_SEL,
	.reset_sm=DP_QSERDES_V8_COM_RESETSM_CNTRL,
	.lock_cmp_en=DP_QSERDES_V8_COM_LOCK_CMP_EN,
	.vco_tune_ctrl=DP_QSERDES_V8_COM_VCO_TUNE_CTRL,
	.vco_tune_map=DP_QSERDES_V8_COM_VCO_TUNE_MAP,
	.clk_select=DP_QSERDES_V8_COM_CLK_SELECT,
	.core_clk_en=DP_QSERDES_V8_COM_CORE_CLK_EN,
	.cmn_config=DP_QSERDES_V8_COM_CMN_CONFIG_1,
	.svs_clk_sel=DP_QSERDES_V8_COM_SVS_MODE_CLK_SEL,
	.clk_fwd=DP_QSERDES_V8_COM_CLK_FWD_CONFIG_1,
	.cmn_status=DP_QSERDES_V8_COM_CMN_STATUS,
	.ready_status=DP_QSERDES_V8_COM_C_READY_STATUS,
};

static const qcom_edp_pll_rate pll_rates_v4[4]={
	{1620,0x05,0x69,0x80,0x07,0x6f,0x08,0,0},
	{2700,0x03,0x69,0x80,0x07,0x0f,0x0e,0,0},
	{5400,0x01,0x8c,0x00,0x0a,0x1f,0x1c,0,0},
	{8100,0x00,0x69,0x80,0x07,0x2f,0x2a,0,0},
};
static const qcom_edp_pll_rate pll_rates_v6[4]={
	{1620,0x05,0x34,0xc0,0x0b,0x37,0x04,0x71,0x0c},
	{2700,0x03,0x34,0xc0,0x0b,0x07,0x07,0x71,0x0c},
	{5400,0x01,0x46,0x00,0x05,0x0f,0x0e,0x97,0x10},
	{8100,0x00,0x34,0xc0,0x0b,0x17,0x15,0x71,0x0c},
};
static const qcom_edp_pll_rate pll_rates_v8[4]={
	{1620,0x05,0x34,0xc0,0x0b,0x37,0x04,0x71,0x0c},
	{2700,0x03,0x34,0xc0,0x0b,0x07,0x07,0x71,0x0c},
	{5400,0x02,0x4f,0xa0,0x01,0x18,0x15,0x14,0x25},
	{8100,0x02,0x4f,0xa0,0x01,0x18,0x15,0x14,0x25},
};

const qcom_edp_cfg qcom_edp_sa8775p_cfg={
	.regs=&pll_regs_v4,
	.rates=pll_rates_v4,
	.dp_swing=&dp_swing_default,
	.edp_swing=&edp_swing_default,
	.aux_cfg=aux_cfg_v5,
	.vco_div=vco_div_v4,
	.generation=QCOM_EDP_V4,
	.ldo=QCOM_EDP_LDO_V4,
	.default_edp=false,
};

const qcom_edp_cfg qcom_edp_sc7280_cfg={
	.regs=&pll_regs_v4,
	.rates=pll_rates_v4,
	.dp_swing=&dp_swing_default,
	.edp_swing=&edp_swing_v3,
	.aux_cfg=aux_cfg_v4,
	.vco_div=vco_div_v4,
	.generation=QCOM_EDP_V4,
	.ldo=QCOM_EDP_LDO_V3,
	.default_edp=false,
};

const qcom_edp_cfg qcom_edp_sc8180x_cfg={
	.regs=&pll_regs_v4,
	.rates=pll_rates_v4,
	.dp_swing=&dp_swing_v2,
	.edp_swing=&edp_swing_v2,
	.aux_cfg=aux_cfg_v4,
	.vco_div=vco_div_v4,
	.generation=QCOM_EDP_V4,
	.ldo=QCOM_EDP_LDO_V3,
	.default_edp=false,
};

const qcom_edp_cfg qcom_edp_sc8280xp_dp_cfg={
	.regs=&pll_regs_v4,
	.rates=pll_rates_v4,
	.dp_swing=&dp_swing_default,
	.edp_swing=&edp_swing_default,
	.aux_cfg=aux_cfg_v4,
	.vco_div=vco_div_v4,
	.generation=QCOM_EDP_V4,
	.ldo=QCOM_EDP_LDO_V4,
	.default_edp=false,
};

const qcom_edp_cfg qcom_edp_sc8280xp_edp_cfg={
	.regs=&pll_regs_v4,
	.rates=pll_rates_v4,
	.dp_swing=&dp_swing_default,
	.edp_swing=&edp_swing_default,
	.aux_cfg=aux_cfg_v4,
	.vco_div=vco_div_v4,
	.generation=QCOM_EDP_V4,
	.ldo=QCOM_EDP_LDO_V4,
	.default_edp=true,
};

const qcom_edp_cfg qcom_edp_x1e80100_cfg={
	.regs=&pll_regs_v6,
	.rates=pll_rates_v6,
	.dp_swing=&dp_swing_default,
	.edp_swing=&edp_swing_default,
	.aux_cfg=aux_cfg_v4,
	.vco_div=vco_div_v4,
	.generation=QCOM_EDP_V6,
	.ldo=QCOM_EDP_LDO_V6,
	.default_edp=false,
};

const qcom_edp_cfg qcom_edp_glymur_cfg={
	.regs=&pll_regs_v8,
	.rates=pll_rates_v8,
	.dp_swing=&dp_swing_v8,
	.edp_swing=&edp_swing_default,
	.aux_cfg=aux_cfg_v8,
	.vco_div=vco_div_v8,
	.generation=QCOM_EDP_V8,
	.ldo=QCOM_EDP_LDO_V6,
	.default_edp=false,
};
