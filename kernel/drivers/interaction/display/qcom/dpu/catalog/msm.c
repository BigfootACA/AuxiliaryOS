/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"catalog.h"

const qcom_dpu_variant dpu_v1_15_msm8917={
	.name="MSM8917",
	.core_major=1,
	.core_minor=15,
	.pipe_count=1,
	.intf_count=2,
	.ctl={0x1000},
	.sspp={0x24000},
	.lm={0x44000},
	.lm_id={0},
	.sspp_id={DPU_SSPP_DMA0},
	.intf={0,0x6a800},
	.intf_type={DPU_INTF_UNUSED,DPU_INTF_DSI},
	.maximum_offset=0x6a8ac,
};

const qcom_dpu_variant dpu_v1_14_msm8937={
	.name="MSM8937",
	.core_major=1,
	.core_minor=14,
	.pipe_count=2,
	.intf_count=3,
	.ctl={0x1000,0x1200},
	.sspp={0x24000,0x4000},
	.lm={0x44000,0x45000},
	.lm_id={0,1},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_VIG0},
	.intf={0,0x6a800,0x6b000},
	.intf_type={DPU_INTF_UNUSED,DPU_INTF_DSI,DPU_INTF_DSI},
	.maximum_offset=0x6b0ac,
};

const qcom_dpu_variant dpu_v1_16_msm8953={
	.name="MSM8953",
	.core_major=1,
	.core_minor=16,
	.pipe_count=2,
	.intf_count=3,
	.ctl={0x1000,0x1200},
	.sspp={0x24000,0x4000},
	.lm={0x44000,0x45000},
	.lm_id={0,1},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_VIG0},
	.intf={0,0x6a800,0x6b000},
	.intf_type={DPU_INTF_UNUSED,DPU_INTF_DSI,DPU_INTF_DSI},
	.maximum_offset=0x6b0ac,
};

const qcom_dpu_variant dpu_v1_7_msm8996={
	.name="MSM8996",
	.core_major=1,
	.core_minor=7,
	.pipe_count=4,
	.intf_count=4,
	.ctl={0x1000,0x1200,0x1400,0x1600},
	.sspp={0x24000,0x26000,0x4000,0x6000},
	.lm={0x44000,0x45000,0x46000,0x49000},
	.lm_id={0,1,2,5},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1,DPU_SSPP_VIG0,DPU_SSPP_VIG1},
	.intf={0x6a000,0x6a800,0x6b000,0x6b800},
	.intf_type={DPU_INTF_UNUSED,DPU_INTF_DSI,DPU_INTF_DSI,DPU_INTF_UNUSED},
	.maximum_offset=0x6b8ac,
};

const qcom_dpu_variant dpu_v3_0_msm8998={
	.name="MSM8998",
	.core_major=3,
	.core_minor=0,
	.pipe_count=4,
	.intf_count=4,
	.ctl={0x1000,0x1200,0x1400,0x1600},
	.sspp={0x24000,0x26000,0x28000,0x2a000},
	.lm={0x44000,0x45000,0x46000,0x49000},
	.lm_id={0,1,2,5},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1,DPU_SSPP_DMA2,DPU_SSPP_DMA3},
	.intf={0x6a000,0x6a800,0x6b000,0x6b800},
	.intf_type={DPU_INTF_DP,DPU_INTF_DSI,DPU_INTF_DSI,DPU_INTF_UNUSED},
	.maximum_offset=0x6b8ac,
	.split_display=true,
};
