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
static const vcodec_icc icc[]={
	{"video-mem",0,0},
	{"cpu-cfg",1000,1000},
	{NULL,0,0},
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
	.icc=icc,
	.freq=NULL,			/* DT OPP table; fallback table is work package C */
	.bw_dec=NULL,.bw_enc=NULL,	/* venus/core.c:938,945, work package C */
	.caps=caps,
	.ncaps=ARRAY_SIZE(caps),
	.max_sessions=16,
	.num_vpp=0,
	.max_mbps=3110400,		/* 4096x2160 at 90 fps */
	.max_mbpf=0,
	.fps_max=0,
	.cp={.cp_start=0,.cp_size=0x70800000,.nonpixel_start=0,.nonpixel_size=0},
	.quirks=0,
};
