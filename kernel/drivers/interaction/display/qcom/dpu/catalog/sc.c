/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"catalog.h"

const qcom_dpu_variant dpu_v6_2_sc7180={
	.name="SC7180",
	.core_major=6,
	.core_minor=2,
	.pipe_count=2,
	.intf_count=2,
	.ctl={0x1000,0x1200},
	.sspp={0x24000,0x26000},
	.lm={0x44000,0x45000},
	.lm_id={0,1},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1},
	.intf={0x6a000,0x6a800},
	.intf_type={DPU_INTF_DP,DPU_INTF_DSI},
	.maximum_offset=0x6a8ac,
};

const qcom_dpu_variant dpu_v7_2_sc7280={
	.name="SC7280",
	.core_major=7,
	.core_minor=2,
	.pipe_count=3,
	.intf_count=6,
	.ctl={0x15000,0x16000,0x17000},
	.sspp={0x24000,0x26000,0x28000},
	.lm={0x44000,0x46000,0x47000},
	.lm_id={0,2,3},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1,DPU_SSPP_DMA2},
	.intf={0x34000,0x35000,0,0,0,0x39000},
	.intf_type={DPU_INTF_DP,DPU_INTF_DSI,DPU_INTF_UNUSED,
		DPU_INTF_UNUSED,DPU_INTF_UNUSED,DPU_INTF_DP},
	.maximum_offset=0x47028,
};

const qcom_dpu_variant dpu_v5_1_sc8180x={
	.name="SC8180X",
	.core_major=5,
	.core_minor=1,
	.pipe_count=6,
	.intf_count=6,
	.ctl={0x1000,0x1200,0x1400,0x1600,0x1800,0x1a00},
	.sspp={0x24000,0x26000,0x28000,0x2a000,0x4000,0x6000},
	.lm={0x44000,0x45000,0x46000,0x47000,0x48000,0x49000},
	.lm_id={0,1,2,3,4,5},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1,DPU_SSPP_DMA2,DPU_SSPP_DMA3,
		DPU_SSPP_VIG0,DPU_SSPP_VIG1},
	.intf={0x6a000,0x6a800,0x6b000,0x6b800,0x6c000,0x6c800},
	.intf_type={DPU_INTF_DP,DPU_INTF_DSI,DPU_INTF_DSI,
		DPU_INTF_DP,DPU_INTF_DP,DPU_INTF_DP},
	.maximum_offset=0x6c8ac,
};

const qcom_dpu_variant dpu_v8_0_sc8280xp={
	.name="SC8280XP",
	.core_major=8,
	.core_minor=0,
	.pipe_count=6,
	.intf_count=9,
	.ctl={0x15000,0x16000,0x17000,0x18000,0x19000,0x1a000},
	.sspp={0x24000,0x26000,0x28000,0x2a000,0x4000,0x6000},
	.lm={0x44000,0x45000,0x46000,0x47000,0x48000,0x49000},
	.lm_id={0,1,2,3,4,5},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1,DPU_SSPP_DMA2,DPU_SSPP_DMA3,
		DPU_SSPP_VIG0,DPU_SSPP_VIG1},
	.intf={0x34000,0x35000,0x36000,0x37000,0x38000,0x39000,
		0x3a000,0x3b000,0x3c000},
	.intf_type={DPU_INTF_DP,DPU_INTF_DSI,DPU_INTF_DSI,DPU_INTF_DP,
		DPU_INTF_DP,DPU_INTF_DP,DPU_INTF_DP,DPU_INTF_DP,DPU_INTF_DP},
	.maximum_offset=0x49028,
};
