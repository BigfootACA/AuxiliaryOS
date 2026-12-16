// SPDX-License-Identifier: GPL-2.0-only
/* Venus on SDM845 (HFI 4xx). Values: Linux venus/core.c sdm845_res_v2, hfi_platform_v4.c. */
#include<defines.h>
#include<stddef.h>
#include"vcodec.h"

static const char*const clocks[]={
	"core","iface","bus","vcodec0_core","vcodec0_bus","vcodec1_core","vcodec1_bus",NULL,
};
static const char*const power_domains[]={"venus","vcodec0","vcodec1",NULL};
static const char*const opp_domains[]={"cx",NULL};
static const char*const resets[]={NULL};
/* core_clks_set_rate (venus/pm_helpers.c:90): the OPP clock, then each codec's core clock. */
static const char*const rate_clocks[]={"core","vcodec0_core","vcodec1_core",NULL};
/* venus_runtime_resume (venus/core.c:701,705): kbps_to_icc(20000) and kbps_to_icc(1000), no peak. */
static const vcodec_icc icc[]={
	{"video-mem",2500,0},
	{"cpu-cfg",125,0},
	{NULL,0,0},
};
/* sdm845_freq_table, venus/core.c:929 */
static const vcodec_freq freq[]={
	{244800,100000000},		/* 1920x1080@30 */
	{489600,200000000},		/* 1920x1080@60 */
	{972000,330000000},		/* 3840x2160@30 */
	{1944000,404000000},		/* 3840x2160@60 */
	{2073600,444000000},		/* 4096x2160@60 */
	{3110400,533000000},		/* 4096x2160@90 */
	{0,0},
};
/* sdm845_bw_table_dec and _enc, venus/core.c:938-950 (avg, peak; the 10-bit columns are 0) */
static const vcodec_bw bw_dec[]={
	{244800,530000,659000},		/* 1920x1080@30 */
	{489600,1040000,1298000},	/* 1920x1080@60 */
	{1036800,1987000,2797000},	/* 4096x2160@30 */
	{2073600,3929000,5551000},	/* 4096x2160@60 */
	{0,0,0},
};
static const vcodec_bw bw_enc[]={
	{244800,370000,495000},		/* 1920x1080@30 */
	{489600,723000,973000},		/* 1920x1080@60 */
	{972000,951000,1434000},	/* 3840x2160@30 */
	{1944000,1612000,2416000},	/* 3840x2160@60 */
	{0,0,0},
};

static const char*const h264_dec[]={"baseline","constrained-baseline","main","high","constrained-high",NULL};
static const char*const hevc_dec[]={"main","main10",NULL};
static const char*const vp9_dec[]={"profile0","profile2",NULL};
static const char*const vp8_dec[]={"version0",NULL};
static const char*const mpeg2_dec[]={"simple","main",NULL};
static const char*const h264_enc[]={"baseline","constrained-baseline","main","high",NULL};
static const char*const hevc_enc[]={"main",NULL};

static const vcodec_caps_row caps[]={
	{"h264",VCODEC_DECODE,h264_dec,"5.2",96,4096,96,4096,true},
	{"hevc",VCODEC_DECODE,hevc_dec,"6",96,4096,96,4096,true},
	{"vp9",VCODEC_DECODE,vp9_dec,NULL,96,4096,96,4096,true},
	{"vp8",VCODEC_DECODE,vp8_dec,NULL,96,4096,96,4096,false},
	{"mpeg2",VCODEC_DECODE,mpeg2_dec,"high-1440",96,1920,96,1920,false},
	{"h264",VCODEC_ENCODE,h264_enc,NULL,96,4096,96,4096,true},
	{"hevc",VCODEC_ENCODE,hevc_enc,NULL,96,4096,96,4096,true},
};

const vcodec_soc vcodec_soc_sdm845={
	.name="sdm845",
	.hfi=VCODEC_HFI_GEN1,
	.vpu=NULL,			/* vpu-venus4.c, work package C */
	.firmware="qcom/venus-5.2/venus.mbn",
	.pas_id=9,
	.clocks=clocks,
	.power_domains=power_domains,
	.opp_domains=opp_domains,
	.resets=resets,
	.rate_clocks=rate_clocks,
	.icc=icc,
	.freq=freq,
	.bw_dec=bw_dec,
	.bw_enc=bw_enc,
	.mb_cycles_vpp_dec=200,		/* codec_freq_data, venus/hfi_platform_v4.c:395 */
	.mb_cycles_vpp_enc=675,
	.mb_cycles_vsp=10,
	.caps=caps,
	.ncaps=ARRAY_SIZE(caps),
	.max_sessions=16,
	.num_vpp=0,
	.max_mbps=3110400,		/* 4096x2160 at 90 fps */
	.max_mbpf=0,
	.fps_max=0,
	/* sdm845_res_v2, venus/core.c:998-1001; the vendor tree's venus_ns and venus_sec_non_pixel pools agree */
	.cp={.cp_start=0,.cp_size=0x70800000,.nonpixel_start=0x01000000,.nonpixel_size=0x24800000},
	.quirks=0,
};
