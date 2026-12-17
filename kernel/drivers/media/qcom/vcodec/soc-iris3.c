// SPDX-License-Identifier: GPL-2.0-only
/* Iris VPU 3.x on SM8550, SM8650, SM8750 (HFI gen2). Values: Linux iris_platform_vpu3x.c, iris_platform_sm8*.h. */
#include<defines.h>
#include<stddef.h>
#include"vcodec.h"

static const char*const clocks_vpu3[]={"iface","core","vcodec0_core",NULL};
static const char*const clocks_vpu35[]={
	"iface","core","vcodec0_core","iface1","core_freerun","vcodec0_core_freerun",NULL,
};
static const char*const power_domains[]={"venus","vcodec0",NULL};
static const char*const opp_domains[]={"mxc","mmcx",NULL};
static const char*const resets_sm8550[]={"bus",NULL};
static const char*const resets_sm8650[]={"bus","core",NULL};
static const char*const resets_sm8750[]={"bus0","bus1","core","vcodec0_core",NULL};
static const char*const controller_resets_sm8650[]={"xo",NULL};	/* sm8650_controller_reset_table */
static const char*const rate_clocks[]={"vcodec0_core",NULL};		/* iris_opp_clk_table_vpu3x */
static const vcodec_icc icc[]={
	{"cpu-cfg",1000,1000},
	{"video-mem",1000,15000000},
	{NULL,0,0},
};
/* Decode bandwidth by load (16x16 macroblocks per second); iris_bw_table_dec_vpu3x, iris_platform_vpu3x.c:65. */
static const vcodec_bw bw_dec[]={
	{244800,294000,294000},		/* 1080p30 */
	{489600,567000,567000},		/* 1080p60 */
	{1036800,826000,826000},	/* 4096x2160p30 */
	{2073600,1608000,1608000},	/* 4096x2160p60 */
	{0,0,0},
};
/*
 * Fallback rates, used only without an OPP table and without OPP domains:
 * the upstream iris_opp_table of each SoC's dtsi (design appendix A).
 */
static const vcodec_freq freq_sm8550[]={
	{0,240000000},{0,338000000},{0,366000000},{0,444000000},{0,533333334},{0,0},
};
static const vcodec_freq freq_sm8650[]={
	{0,196000000},{0,300000000},{0,380000000},{0,435000000},{0,480000000},{0,533333334},{0,0},
};
static const vcodec_freq freq_sm8750[]={
	{0,240000000},{0,338000000},{0,420000000},{0,444000000},{0,533333334},{0,570000000},{0,630000000},{0,0},
};

static const char*const h264_dec[]={"baseline","constrained-baseline","main","high","constrained-high",NULL};
static const char*const hevc_dec[]={"main","main-still-picture","main10",NULL};
static const char*const vp9_dec[]={"profile0","profile2",NULL};
static const char*const av1_dec[]={"main",NULL};
/* What the encoder sets up from NV12 (inst.c): no 10-bit profile, no constrained high. */
static const char*const h264_enc[]={"baseline","constrained-baseline","main","high",NULL};
static const char*const hevc_enc[]={"main",NULL};

static const vcodec_caps_row caps[]={
	{"h264",VCODEC_DECODE,h264_dec,"6.2",96,8192,96,8192,true},
	{"hevc",VCODEC_DECODE,hevc_dec,"6.2",96,8192,96,8192,true},
	{"vp9",VCODEC_DECODE,vp9_dec,"6.0",96,8192,96,8192,true},
	{"av1",VCODEC_DECODE,av1_dec,"6.1",96,8192,96,8192,false},
	{"h264",VCODEC_ENCODE,h264_enc,"6.0",96,8192,96,8192,true},
	{"hevc",VCODEC_ENCODE,hevc_enc,"6.2",96,8192,96,8192,true},
};

#define IRIS3_COMMON \
	.hfi=VCODEC_HFI_GEN2, \
	.vpu=&vcodec_vpu_iris3, \
	.pas_id=9, \
	.power_domains=power_domains, \
	.opp_domains=opp_domains, \
	.rate_clocks=rate_clocks, \
	.icc=icc, \
	.bw_dec=bw_dec, \
	.bw_enc=bw_dec,			/* iris_calc_bw (iris_power.c:16) votes the decoder table for encoding too */ \
	.mb_cycles_vpp_dec=200,		/* platform_inst_cap_sm8550 (iris_platform_sm8550.h) */ \
	.mb_cycles_vpp_enc=200, \
	.mb_cycles_fw=489583, \
	.mb_cycles_fw_vpp=66234, \
	.caps=caps, \
	.ncaps=ARRAY_SIZE(caps), \
	.max_sessions=16, \
	.num_vpp=4, \
	.max_mbps=(7680ULL*4320/256)*60, \
	.max_mbpf=8192ULL*4352/256, \
	.fps_max=480, \
	.cp={.cp_start=0,.cp_size=0x25800000,.nonpixel_start=0x01000000,.nonpixel_size=0x24800000}

const vcodec_soc vcodec_soc_sm8550={
	.name="sm8550",
	.firmware="qcom/vpu/vpu30_p4.mbn",
	.clocks=clocks_vpu3,
	.resets=resets_sm8550,
	.freq=freq_sm8550,
	.quirks=0,			/* iris_vpu3_ops */
	IRIS3_COMMON,
};

const vcodec_soc vcodec_soc_sm8650={
	.name="sm8650",
	.firmware="qcom/vpu/vpu33_p4.mbn",
	.clocks=clocks_vpu3,
	.resets=resets_sm8650,
	.controller_resets=controller_resets_sm8650,
	.freq=freq_sm8650,
	.quirks=VCODEC_Q_NOC_LPI_RETRY|VCODEC_Q_NOC_CORE_RESET|VCODEC_Q_VPU33_BUFFERS,	/* iris_vpu33_ops */
	IRIS3_COMMON,
};

const vcodec_soc vcodec_soc_sm8750={
	.name="sm8750",
	.firmware="qcom/vpu/vpu35_p4.mbn",
	.clocks=clocks_vpu35,
	.resets=resets_sm8750,
	.freq=freq_sm8750,
	.quirks=VCODEC_Q_VPU35_SPARE|VCODEC_Q_NOC_LPI_RETRY|VCODEC_Q_FREERUN_CLOCKS|VCODEC_Q_VPU33_BUFFERS,	/* iris_vpu35_ops */
	IRIS3_COMMON,
};
