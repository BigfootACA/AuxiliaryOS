/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * SM8750 video clock controller, from Linux drivers/clk/qcom/videocc-sm8750.c
 * and the vendor videocc-sun.c. Clock and power domain numbers are the
 * binding's (qcom,sm8750-videocc.h), which qcom,videocc-sun.h shares; only
 * the vendor reset numbers differ.
 */

#include"qcom-gcc-types.h"

enum{
	VIDEO_CC_AHB_CLK_SRC=1,VIDEO_CC_MVS0_CLK=2,VIDEO_CC_MVS0_CLK_SRC=3,VIDEO_CC_MVS0_DIV_CLK_SRC=4,
	VIDEO_CC_MVS0_FREERUN_CLK=5,VIDEO_CC_MVS0_SHIFT_CLK=6,VIDEO_CC_MVS0C_CLK=7,
	VIDEO_CC_MVS0C_DIV2_DIV_CLK_SRC=8,VIDEO_CC_MVS0C_FREERUN_CLK=9,VIDEO_CC_MVS0C_SHIFT_CLK=10,
	VIDEO_CC_PLL0=11,VIDEO_CC_SLEEP_CLK_SRC=13,VIDEO_CC_XO_CLK_SRC=15,VIDEO_CC_NUM_CLOCKS=16,
};

/* Inputs by position: bi_tcxo, bi_tcxo_ao, sleep_clk. */
static const qcom_gcc_parent_desc sm8750_video_parents[]={
	{NULL,-1,0,0},				/* 0: video_cc_pll0 */
	{NULL,-1,1,0},				/* 1: ahb and xo roots */
	{NULL,-1,0,0},				/* 2-3: mvs0 root */
	{NULL,VIDEO_CC_PLL0,-1,1},
	{NULL,VIDEO_CC_MVS0_CLK_SRC,-1,0},	/* 4: both read-only dividers */
	{NULL,VIDEO_CC_MVS0_DIV_CLK_SRC,-1,0},	/* 5: mvs0 branches */
	{NULL,VIDEO_CC_MVS0C_DIV2_DIV_CLK_SRC,-1,0},	/* 6: mvs0c branches */
	{NULL,VIDEO_CC_XO_CLK_SRC,-1,0},	/* 7: shift branches */
	{NULL,-1,2,0},				/* 8: sleep root */
};

static const qcom_gcc_rate sm8750_video_rates[]={
	{19200000U,0U,1U,0U,0U},
	{720000000U,1U,1U,0U,0U},
	{1014000000U,1U,1U,0U,0U},
	{1260000000U,1U,1U,0U,0U},
	{1332000000U,1U,1U,0U,0U},
	{1600000000U,1U,1U,0U,0U},
	{1710000000U,1U,1U,0U,0U},
	{1890000000U,1U,1U,0U,0U},
	{32000U,0U,1U,0U,0U},
};

static const qcom_gcc_divider sm8750_video_dividers[]={
	{0},
};

static const qcom_gcc_pll_config sm8750_video_pll_configs[]={
	{
		.type=QCOM_PLL_TYPE_TAYCAN_ELU,.offset=0x0U,.l=0x25U,.cal_l=0x44U,.alpha=0x8000U,
		.config_ctl=0x19660387U,.config_ctl_hi=0x098060a0U,.config_ctl_hi1=0xb416cb20U,
		.user_ctl=0x0U,.user_ctl_hi=0x2U,
	},
};

#define VIDEO_BRANCH(_name,_reg,_check,_hwcg,_parent) \
	{.name=_name,.type=QCOM_CLK_BRANCH,.flags=QCOM_CLK_RATE_PARENT,.reg=_reg,.mask=0x1U, \
	 .halt_reg=_reg,.hwcg_reg=(_hwcg)?(_reg):0U,.halt_check=_check,.hwcg_bit=(_hwcg)?1U:0U, \
	 .branch_mode=QCOM_BRANCH_MODE_STATUS2,.parent_start=_parent,.parent_count=1U}
#define VIDEO_RCG(_name,_flags,_reg,_rate,_rates,_parent,_parents) \
	{.name=_name,.type=QCOM_CLK_RCG2,.flags=_flags,.reg=_reg,.width=5U, \
	 .rate_start=_rate,.rate_count=_rates,.parent_start=_parent,.parent_count=_parents}
#define VIDEO_DIV_RO(_name,_reg) \
	{.name=_name,.type=QCOM_CLK_DIV_RO,.flags=QCOM_CLK_RATE_PARENT,.reg=_reg,.width=4U, \
	 .parent_start=4U,.parent_count=1U}

/* video_cc_ahb_clk, video_cc_sleep_clk and video_cc_xo_clk stay on through the inits. */
static const qcom_gcc_clock_desc sm8750_video_clocks[VIDEO_CC_NUM_CLOCKS]={
	[VIDEO_CC_AHB_CLK_SRC]=VIDEO_RCG("video_cc_ahb_clk_src",QCOM_CLK_RATE_PARENT,0x8018U,0U,1U,1U,1U),
	[VIDEO_CC_MVS0_CLK]=VIDEO_BRANCH("video_cc_mvs0_clk",0x807cU,QCOM_BRANCH_VOTED|QCOM_BRANCH_HALT,true,5U),
	[VIDEO_CC_MVS0_CLK_SRC]=VIDEO_RCG("video_cc_mvs0_clk_src",QCOM_CLK_RATE_PARENT|QCOM_CLK_RCG_SHARED,
		0x8000U,1U,7U,2U,2U),
	[VIDEO_CC_MVS0_DIV_CLK_SRC]=VIDEO_DIV_RO("video_cc_mvs0_div_clk_src",0x809cU),
	[VIDEO_CC_MVS0_FREERUN_CLK]=VIDEO_BRANCH("video_cc_mvs0_freerun_clk",0x808cU,QCOM_BRANCH_HALT,false,5U),
	[VIDEO_CC_MVS0_SHIFT_CLK]=VIDEO_BRANCH("video_cc_mvs0_shift_clk",0x80d8U,QCOM_BRANCH_VOTED|QCOM_BRANCH_HALT,true,7U),
	[VIDEO_CC_MVS0C_CLK]=VIDEO_BRANCH("video_cc_mvs0c_clk",0x804cU,QCOM_BRANCH_HALT,false,6U),
	[VIDEO_CC_MVS0C_DIV2_DIV_CLK_SRC]=VIDEO_DIV_RO("video_cc_mvs0c_div2_div_clk_src",0x8060U),
	[VIDEO_CC_MVS0C_FREERUN_CLK]=VIDEO_BRANCH("video_cc_mvs0c_freerun_clk",0x805cU,QCOM_BRANCH_HALT,false,6U),
	[VIDEO_CC_MVS0C_SHIFT_CLK]=VIDEO_BRANCH("video_cc_mvs0c_shift_clk",0x80dcU,QCOM_BRANCH_VOTED|QCOM_BRANCH_HALT,true,7U),
	[VIDEO_CC_PLL0]={.name="video_cc_pll0",.type=QCOM_CLK_PLL,.reg=0x0U,.shift=QCOM_PLL_TYPE_TAYCAN_ELU,
		.width=QCOM_PLL_ALPHA_WIDTH,.parent_start=0U,.parent_count=1U},
	[VIDEO_CC_SLEEP_CLK_SRC]=VIDEO_RCG("video_cc_sleep_clk_src",QCOM_CLK_RATE_PARENT,0x80e0U,8U,1U,8U,1U),
	[VIDEO_CC_XO_CLK_SRC]=VIDEO_RCG("video_cc_xo_clk_src",QCOM_CLK_RATE_PARENT,0x80bcU,0U,1U,1U,1U),
};

/* qcom,sm8750-videocc.h order. */
static const qcom_gcc_reset_desc sm8750_video_resets[]={
	{0x80a0U,0U,0x0U,1U,0U,true},		/* VIDEO_CC_INTERFACE_BCR */
	{0x8064U,0U,0x0U,1U,0U,true},		/* VIDEO_CC_MVS0_BCR */
	{0x804cU,2U,0x0U,1U,0U,true},		/* VIDEO_CC_MVS0C_CLK_ARES */
	{0x8030U,0U,0x0U,1U,0U,true},		/* VIDEO_CC_MVS0C_BCR */
	{0x808cU,2U,0x0U,1U,0U,true},		/* VIDEO_CC_MVS0_FREERUN_CLK_ARES */
	{0x805cU,2U,0x0U,1U,0U,true},		/* VIDEO_CC_MVS0C_FREERUN_CLK_ARES */
	{0x80d4U,2U,0x0U,1U,0U,true},		/* VIDEO_CC_XO_CLK_ARES */
};

/* The vendor tree votes MM and MXC for mvs0c through vdd_mm_mxc_voter. */
static const qcom_gcc_gdsc_desc sm8750_video_gdscs[]={
	{.name="video_cc_mvs0_gdsc",.gdscr=0x8068U,
	 .flags=QCOM_GDSC_POLL_CFG|QCOM_GDSC_RETAIN_FF|QCOM_GDSC_HW_TRIGGER,
	 .pwrsts=QCOM_GDSC_PWRSTS_OFF|QCOM_GDSC_PWRSTS_ON,.en_rest_wait=2U,.en_few_wait=2U,.clk_dis_wait=6U,
	 .parent=1},
	{.name="video_cc_mvs0c_gdsc",.gdscr=0x8034U,.supply="vdd_mm_mxc_voter",
	 .flags=QCOM_GDSC_POLL_CFG|QCOM_GDSC_RETAIN_FF,
	 .pwrsts=QCOM_GDSC_PWRSTS_OFF|QCOM_GDSC_PWRSTS_ON,.en_rest_wait=2U,.en_few_wait=2U,.clk_dis_wait=6U,
	 .parent=-1},
};

/*
 * clk_sm8750_regs_configure: maximum control data download delay for mvs0
 * and mvs0c, and the 0x9f24 enable. The always-on AHB, sleep and XO
 * branches. The free-running mvs0 branch's memories (Linux clk_mem_branch,
 * an inverted enable at 0x8090 bit 3) are left powered, as no mem-branch
 * clock type exists here.
 */
static const qcom_gcc_reg_init sm8750_video_inits[]={
	{0U,0x8074U,0x3e00000U,0x3e00000U},
	{0U,0x8040U,0x3e00000U,0x3e00000U},
	{0U,0x9f24U,0x1U,0x1U},
	{0U,0x80a4U,0x1U,0x1U},
	{0U,0x80f8U,0x1U,0x1U},
	{0U,0x80d4U,0x1U,0x1U},
	{0U,0x8090U,0x8U,0x0U},
};

static const qcom_gcc_profile sm8750_video_profile={
	.compatible="qcom,sm8750-videocc",
	.clocks=sm8750_video_clocks,
	.num_clocks=ARRAY_SIZE(sm8750_video_clocks),
	.parents=sm8750_video_parents,
	.num_parents=ARRAY_SIZE(sm8750_video_parents),
	.rates=sm8750_video_rates,
	.num_rates=ARRAY_SIZE(sm8750_video_rates),
	.dividers=sm8750_video_dividers,
	.num_dividers=ARRAY_SIZE(sm8750_video_dividers),
	.resets=sm8750_video_resets,
	.num_resets=ARRAY_SIZE(sm8750_video_resets),
	.gdscs=sm8750_video_gdscs,
	.num_gdscs=ARRAY_SIZE(sm8750_video_gdscs),
	.pll_configs=sm8750_video_pll_configs,
	.num_pll_configs=ARRAY_SIZE(sm8750_video_pll_configs),
	.inits=sm8750_video_inits,
	.num_inits=ARRAY_SIZE(sm8750_video_inits),
	.num_banks=1,
};

static const char*const sm8750_video_vendor_inputs[]={"bi_tcxo","bi_tcxo_ao","sleep_clk"};

/* qcom,videocc-sun.h numbers the resets alphabetically. */
static const uint16_t sm8750_video_vendor_resets[]={0,1,4,2,3,5,6};

static const qcom_gcc_binding sm8750_video_bindings[]={
	{
		.compatible="qcom,sun-videocc-v2",
		.profile=&sm8750_video_profile,
		.input_names=sm8750_video_vendor_inputs,
		.num_input_names=ARRAY_SIZE(sm8750_video_vendor_inputs),
		.reset_ids=sm8750_video_vendor_resets,
		.num_reset_ids=ARRAY_SIZE(sm8750_video_vendor_resets),
	},
};

static const qcom_gcc_profile*const profiles[]={
	&sm8750_video_profile,
};

/*
 * No per-rate rail votes exist here: the vendor driver scales vdd_mm and
 * vdd_mxc with video_cc_mvs0_clk_src up to TURBO at 1890 MHz, so hold both
 * there (ARC levels are exposed as level + 1). Upstream nodes name the
 * MMCX and MXC power domains instead and carry no supplies.
 */
static const qcom_gcc_supply supplies[]={
	{"vdd_mm",385U},{"vdd_mxc",385U},
};

const qcom_gcc_profile_group qcom_gcc_sm8750_video_profiles={
	.profiles=profiles,
	.count=ARRAY_SIZE(profiles),
	.bindings=sm8750_video_bindings,
	.num_bindings=ARRAY_SIZE(sm8750_video_bindings),
	.supplies=supplies,
	.num_supplies=ARRAY_SIZE(supplies),
};
