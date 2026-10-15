/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"catalog.h"

const qcom_dpu_variant dpu_v9_2_x1e80100={
	.name="X1E80100",
	.core_major=9,
	.core_minor=2,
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
	.intf_ports = (const uint8_t[]){2, 0, 1, 2, 3, 5, 4, 4, 3},
	.maximum_offset=0x49028,
};
