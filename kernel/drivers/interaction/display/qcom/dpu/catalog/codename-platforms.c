/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"catalog.h"

const qcom_dpu_variant dpu_v12_4_eliza={
	.name="ELIZA",
	.core_major=12,
	.core_minor=4,
	.pipe_count=4,
	.intf_count=4,
	.ctl={0x15000,0x16000,0x17000,0x18000},
	.sspp={0x24000,0x26000,0x28000,0x2a000},
	.lm={0x44000,0x45000,0x46000,0x47000},
	.lm_id={0,1,2,3},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1,DPU_SSPP_DMA2,DPU_SSPP_DMA3},
	.intf={0x34000,0x35000,0x36000,0x37000},
	.intf_type={DPU_INTF_DP,DPU_INTF_DSI,DPU_INTF_DSI,DPU_INTF_DP},
	.maximum_offset=0x47228,
};

const qcom_dpu_variant dpu_v12_2_glymur={
	.name="GLYMUR",
	.core_major=12,
	.core_minor=2,
	.pipe_count=8,
	.intf_count=9,
	.ctl={0x15000,0x16000,0x17000,0x18000,0x19000,0x1a000,0x1b000,0x1c000},
	.sspp={0x24000,0x26000,0x28000,0x2a000,0x4000,0x6000,0x8000,0xa000},
	.lm={0x44000,0x45000,0x46000,0x47000,0x48000,0x49000,0x4a000,0x4b000},
	.lm_id={0,1,2,3,4,5,6,7},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1,DPU_SSPP_DMA2,DPU_SSPP_DMA3,
		DPU_SSPP_VIG0,DPU_SSPP_VIG1,DPU_SSPP_VIG2,DPU_SSPP_VIG3},
	.intf={0x34000,0x35000,0x36000,0x37000,0x38000,0x39000,
		0x3a000,0x3b000,0x3c000},
	.intf_type={DPU_INTF_DP,DPU_INTF_DSI,DPU_INTF_DSI,DPU_INTF_DP,
		DPU_INTF_DP,DPU_INTF_DP,DPU_INTF_DP,DPU_INTF_DP,DPU_INTF_DP},
	.maximum_offset=0x4b228,
};

const qcom_dpu_variant dpu_v13_0_kaanapali={
	.name="KAANAPALI",
	.core_major=13,
	.core_minor=0,
	.pipe_count=6,
	.intf_count=4,
	.ctl={0x1f000,0x20000,0x21000,0x22000,0x23000,0x24000},
	.sspp={0x97000,0xa0000,0xa9000,0xb2000,0x2b000,0x34000},
	.lm={0x103000,0x10b000,0x113000,0x11b000,0x123000,0x12b000},
	.lm_id={0,1,2,3,4,5},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1,DPU_SSPP_DMA2,DPU_SSPP_DMA3,
		DPU_SSPP_VIG0,DPU_SSPP_VIG1},
	.intf={0x18d000,0x18e000,0x18f000,0x190000},
	.intf_type={DPU_INTF_DP,DPU_INTF_DSI,DPU_INTF_DSI,DPU_INTF_DP},
	.maximum_offset=0x1900ac,
};
