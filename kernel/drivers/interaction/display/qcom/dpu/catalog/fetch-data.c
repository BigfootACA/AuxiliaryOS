// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../catalog-types.h"
#include "../fetch.h"

const struct dpu_fetch_cfg dpu_fetch_sm8750 = {
	.vbif_size = 0x1074,
	.remap_rp = 0x550,
	.remap_level = 0x590,
	.sspp_mask = BIT(DPU_SSPP_DMA0) | BIT(DPU_SSPP_DMA1) |
		BIT(DPU_SSPP_DMA2) | BIT(DPU_SSPP_DMA3) |
		BIT(DPU_SSPP_VIG0) | BIT(DPU_SSPP_VIG1),
	.clk_ctrl = 0x330,
	.clk_mask = BIT(0),
	.danger = 0x3ffff,
	.safe = 0xfe00,
	.creq = UINT64_C(0x0011222222335777),
	.xin = { 1, 5, 9, 13, 0, 4 },
	.memtype = { 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3 },
	.priority = { 4, 4, 5, 5, 5, 5, 5, 6 },
	.xin_count = 16,
	.level_count = 8,
	.qos_8level = true,
};
