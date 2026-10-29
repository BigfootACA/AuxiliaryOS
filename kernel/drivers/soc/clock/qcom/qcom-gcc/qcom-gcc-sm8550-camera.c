/* SPDX-License-Identifier: GPL-2.0-only */
/* RSC clocks from Linux drivers/clk/qcom/camcc-sm8550.c. */
#include"qcom-gcc-types.h"

enum{
	CAM_CC_DRV_AHB_CLK=58,CAM_CC_DRV_XO_CLK=59,
	CAM_CC_PLL0=111,CAM_CC_PLL0_OUT_EVEN=112,CAM_CC_PLL0_OUT_ODD=113,
	CAM_CC_PLL9=129,CAM_CC_PLL9_OUT_EVEN=130,
	CAM_CC_SLOW_AHB_CLK_SRC=150,CAM_CC_XO_CLK_SRC=151,
};

static const qcom_gcc_parent_desc sm8550_cam_parents[]={
	{NULL,-1,1,0},
	{NULL,CAM_CC_PLL0,-1,1},
	{NULL,CAM_CC_PLL0_OUT_EVEN,-1,2},
	{NULL,CAM_CC_PLL0_OUT_ODD,-1,3},
	{NULL,CAM_CC_PLL9,-1,4},
	{NULL,CAM_CC_PLL9_OUT_EVEN,-1,5},
	{NULL,CAM_CC_SLOW_AHB_CLK_SRC,-1,0},
	{NULL,CAM_CC_XO_CLK_SRC,-1,0},
	{NULL,CAM_CC_PLL0,-1,0},
	{NULL,CAM_CC_PLL9,-1,0},
	{NULL,-1,2,0},
};

static const qcom_gcc_rate sm8550_cam_rates[]={
	{19200000,0,1,0,0},{80000000,2,14,0,0},
};

static const qcom_gcc_divider sm8550_cam_dividers[]={
	{1,2},{2,3},
};

/* RSC clients retain the firmware's PLL rates. */
#define PLL(_id,_name,_reg) \
	[_id]={.name=_name,.type=QCOM_CLK_PLL,.flags=QCOM_CLK_PLL_FIXED|QCOM_CLK_NO_DISABLE, \
		.reg=_reg,.shift=QCOM_PLL_TYPE_LUCID_OLE,.width=16,.parent_count=1}
#define POSTDIV(_id,_name,_reg,_shift,_div,_parent) \
	[_id]={.name=_name,.type=QCOM_CLK_PLL_POSTDIV,.reg=_reg,.shift=_shift,.width=4, \
		.rate_start=_div,.rate_count=1,.parent_start=_parent,.parent_count=1}
#define BRANCH(_id,_name,_reg,_parent) \
	[_id]={.name=_name,.type=QCOM_CLK_BRANCH,.flags=QCOM_CLK_NO_DISABLE, \
		.reg=_reg,.mask=BIT(0),.halt_reg=_reg,.branch_mode=QCOM_BRANCH_MODE_STATUS2, \
		.parent_start=_parent,.parent_count=1}

static const qcom_gcc_clock_desc sm8550_cam_clocks[152]={
	PLL(CAM_CC_PLL0,"cam_cc_pll0",0),
	PLL(CAM_CC_PLL9,"cam_cc_pll9",0x9000),
	POSTDIV(CAM_CC_PLL0_OUT_EVEN,"cam_cc_pll0_out_even",0x18,10,0,8),
	POSTDIV(CAM_CC_PLL0_OUT_ODD,"cam_cc_pll0_out_odd",0x18,14,1,8),
	POSTDIV(CAM_CC_PLL9_OUT_EVEN,"cam_cc_pll9_out_even",0x9018,10,0,9),
	[CAM_CC_SLOW_AHB_CLK_SRC]={
		.name="cam_cc_slow_ahb_clk_src",.type=QCOM_CLK_RCG2,
		.flags=QCOM_CLK_RCG_SHARED|QCOM_CLK_RATE_PARENT,
		.reg=0x10148,.shift=8,.width=5,.rate_count=2,.parent_count=6,
	},
	[CAM_CC_XO_CLK_SRC]={
		.name="cam_cc_xo_clk_src",.type=QCOM_CLK_RCG2,.flags=QCOM_CLK_RCG_SHARED,
		.reg=0x14070,.width=5,.rate_count=1,.parent_start=10,.parent_count=1,
	},
	BRANCH(CAM_CC_DRV_AHB_CLK,"cam_cc_drv_ahb_clk",0x142d8,6),
	BRANCH(CAM_CC_DRV_XO_CLK,"cam_cc_drv_xo_clk",0x142d4,7),
};

#undef PLL
#undef POSTDIV
#undef BRANCH

static const qcom_gcc_reg_init sm8550_cam_inits[]={
	{0,0x1419c,BIT(0),BIT(0)},
	{0,0x142cc,BIT(0),BIT(0)},
};

static const qcom_gcc_profile sm8550_cam_profile={
	.compatible="qcom,sm8550-camcc",
	.clocks=sm8550_cam_clocks,.num_clocks=ARRAY_SIZE(sm8550_cam_clocks),
	.parents=sm8550_cam_parents,.num_parents=ARRAY_SIZE(sm8550_cam_parents),
	.rates=sm8550_cam_rates,.num_rates=ARRAY_SIZE(sm8550_cam_rates),
	.dividers=sm8550_cam_dividers,.num_dividers=ARRAY_SIZE(sm8550_cam_dividers),
	.inits=sm8550_cam_inits,.num_inits=ARRAY_SIZE(sm8550_cam_inits),.num_banks=1,
};

static const char*const sm8550_cam_inputs[]={"iface","bi_tcxo","bi_tcxo_ao"};
static const qcom_gcc_binding sm8550_cam_bindings[]={
	{.compatible="qcom,sm8550-camcc",.profile=&sm8550_cam_profile},
	{.compatible="qcom,kalama-camcc",.profile=&sm8550_cam_profile,
	 .input_names=sm8550_cam_inputs,.num_input_names=ARRAY_SIZE(sm8550_cam_inputs)},
	{.compatible="qcom,kalama-camcc-v2",.profile=&sm8550_cam_profile,
	 .input_names=sm8550_cam_inputs,.num_input_names=ARRAY_SIZE(sm8550_cam_inputs)},
};
static const qcom_gcc_profile*const sm8550_cam_profiles[]={&sm8550_cam_profile};

/* ARC regulator voltages encode the LOW_SVS level plus one. */
static const qcom_gcc_supply sm8550_cam_supplies[]={
	{"vdd_mm",65U},{"vdd_mxa",65U},{"vdd_mxc",65U},
};

const qcom_gcc_profile_group qcom_gcc_sm8550_camera_profiles={
	.profiles=sm8550_cam_profiles,.count=ARRAY_SIZE(sm8550_cam_profiles),
	.bindings=sm8550_cam_bindings,.num_bindings=ARRAY_SIZE(sm8550_cam_bindings),
	.supplies=sm8550_cam_supplies,.num_supplies=ARRAY_SIZE(sm8550_cam_supplies),
};
