/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"catalog.h"
#include "../perf.h"
#include "../fetch.h"

static const struct dpu_perf_cfg sm8750_perf = {
	.bandwidth_margin = 120,
	.clock_margin = 105,
	.prefill_lines = 35,
	.min_dram_kbps = 800000,
	.max_bandwidth_kbps = 28500000,
	.max_mixer_width = 2560,
	.has_3d_merge = true,
};

static const struct dpu_source_cfg sm8750_sources[]={
	{0x24000,8192,0,0,DPU_SSPP_DMA0,1,true,true},
	{0x26000,8192,0,0,DPU_SSPP_DMA1,5,true,true},
	{0x28000,8192,0,0,DPU_SSPP_DMA2,9,true,true},
	{0x2a000,8192,0,0,DPU_SSPP_DMA3,13,true,true},
	{0x2c000,8192,0,0,DPU_SSPP_DMA4,14,true,true},
	{0x2e000,8192,0,0,DPU_SSPP_DMA5,15,true,true},
	{0x4000,8192,0xa00,0x1a00,DPU_SSPP_VIG0,0,false,true},
	{0x6000,8192,0xa00,0x1a00,DPU_SSPP_VIG1,4,false,true},
	{0x8000,8192,0xa00,0x1a00,DPU_SSPP_VIG2,8,false,true},
	{0xa000,8192,0xa00,0x1a00,DPU_SSPP_VIG3,12,false,true},
};

static const struct dpu_mixer_cfg sm8750_mixers={
	.sources=sm8750_sources,.source_count=ARRAY_SIZE(sm8750_sources),
	.mixer_count=8,.stages=11,.stage_base=0x40,.stage_stride=0x30,
};

const qcom_dpu_variant dpu_v6_3_sm6115={
	.name="SM6115",
	.core_major=6,
	.core_minor=3,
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

const qcom_dpu_variant dpu_v5_4_sm6125={
	.name="SM6125",
	.core_major=5,
	.core_minor=4,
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

const qcom_dpu_variant dpu_v5_3_sm6150={
	.name="SM6150",
	.core_major=5,
	.core_minor=3,
	.pipe_count=3,
	.intf_count=4,
	.ctl={0x1000,0x1200,0x1400},
	.sspp={0x24000,0x26000,0x28000},
	.lm={0x44000,0x45000,0x46000},
	.lm_id={0,1,2},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1,DPU_SSPP_DMA2},
	.intf={0x6a000,0x6a800,0,0x6b800},
	.intf_type={DPU_INTF_DP,DPU_INTF_DSI,DPU_INTF_UNUSED,DPU_INTF_DP},
	.maximum_offset=0x6b8ac,
};

const qcom_dpu_variant dpu_v6_4_sm6350={
	.name="SM6350",
	.core_major=6,
	.core_minor=4,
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

const qcom_dpu_variant dpu_v6_9_sm6375={
	.name="SM6375",
	.core_major=6,
	.core_minor=9,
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

const qcom_dpu_variant dpu_v5_2_sm7150={
	.name="SM7150",
	.core_major=5,
	.core_minor=2,
	.pipe_count=4,
	.intf_count=4,
	.ctl={0x1000,0x1200,0x1400,0x1600},
	.sspp={0x24000,0x26000,0x28000,0x4000},
	.lm={0x44000,0x45000,0x46000,0x47000},
	.lm_id={0,1,2,3},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1,DPU_SSPP_DMA2,DPU_SSPP_VIG0},
	.intf={0x6a000,0x6a800,0x6b000,0x6b800},
	.intf_type={DPU_INTF_DP,DPU_INTF_DSI,DPU_INTF_DSI,DPU_INTF_DP},
	.maximum_offset=0x6b8ac,
};

const qcom_dpu_variant dpu_v5_0_sm8150={
	.name="SM8150",
	.core_major=5,
	.core_minor=0,
	.pipe_count=6,
	.intf_count=4,
	.ctl={0x1000,0x1200,0x1400,0x1600,0x1800,0x1a00},
	.sspp={0x24000,0x26000,0x28000,0x2a000,0x4000,0x6000},
	.lm={0x44000,0x45000,0x46000,0x47000,0x48000,0x49000},
	.lm_id={0,1,2,3,4,5},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1,DPU_SSPP_DMA2,DPU_SSPP_DMA3,
		DPU_SSPP_VIG0,DPU_SSPP_VIG1},
	.intf={0x6a000,0x6a800,0x6b000,0x6b800},
	.intf_type={DPU_INTF_DP,DPU_INTF_DSI,DPU_INTF_DSI,DPU_INTF_DP},
	.intf_ports = (const uint8_t[]){2, 0, 1, 2},
	.maximum_offset=0x6b8ac,
};

const qcom_dpu_variant dpu_v6_0_sm8250={
	.name="SM8250",
	.core_major=6,
	.core_minor=0,
	.pipe_count=6,
	.intf_count=4,
	.ctl={0x1000,0x1200,0x1400,0x1600,0x1800,0x1a00},
	.sspp={0x24000,0x26000,0x28000,0x2a000,0x4000,0x6000},
	.lm={0x44000,0x45000,0x46000,0x47000,0x48000,0x49000},
	.lm_id={0,1,2,3,4,5},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1,DPU_SSPP_DMA2,DPU_SSPP_DMA3,
		DPU_SSPP_VIG0,DPU_SSPP_VIG1},
	.intf={0x6a000,0x6a800,0x6b000,0x6b800},
	.intf_type={DPU_INTF_DP,DPU_INTF_DSI,DPU_INTF_DSI,DPU_INTF_DP},
	.intf_ports = (const uint8_t[]){2, 0, 1, 2},
	.maximum_offset=0x6b8ac,
};

const qcom_dpu_variant dpu_v7_0_sm8350={
	.name="SM8350",
	.core_major=7,
	.core_minor=0,
	.pipe_count=6,
	.intf_count=4,
	.ctl={0x15000,0x16000,0x17000,0x18000,0x19000,0x1a000},
	.sspp={0x24000,0x26000,0x28000,0x2a000,0x4000,0x6000},
	.lm={0x44000,0x45000,0x46000,0x47000,0x48000,0x49000},
	.lm_id={0,1,2,3,4,5},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1,DPU_SSPP_DMA2,DPU_SSPP_DMA3,
		DPU_SSPP_VIG0,DPU_SSPP_VIG1},
	.intf={0x34000,0x35000,0x36000,0x37000},
	.intf_type={DPU_INTF_DP,DPU_INTF_DSI,DPU_INTF_DSI,DPU_INTF_DP},
	.intf_ports = (const uint8_t[]){2, 0, 1, 2},
	.maximum_offset=0x49028,
};

const qcom_dpu_variant dpu_v8_1_sm8450={
	.name="SM8450",
	.core_major=8,
	.core_minor=1,
	.pipe_count=6,
	.intf_count=4,
	.ctl={0x15000,0x16000,0x17000,0x18000,0x19000,0x1a000},
	.sspp={0x24000,0x26000,0x28000,0x2a000,0x4000,0x6000},
	.lm={0x44000,0x45000,0x46000,0x47000,0x48000,0x49000},
	.lm_id={0,1,2,3,4,5},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1,DPU_SSPP_DMA2,DPU_SSPP_DMA3,
		DPU_SSPP_VIG0,DPU_SSPP_VIG1},
	.intf={0x34000,0x35000,0x36000,0x37000},
	.intf_type={DPU_INTF_DP,DPU_INTF_DSI,DPU_INTF_DSI,DPU_INTF_DP},
	.intf_ports = (const uint8_t[]){2, 0, 1, 2},
	.maximum_offset=0x49028,
};

const qcom_dpu_variant dpu_v9_0_sm8550={
	.name="SM8550",
	.core_major=9,
	.core_minor=0,
	.pipe_count=6,
	.intf_count=4,
	.ctl={0x15000,0x16000,0x17000,0x18000,0x19000,0x1a000},
	.sspp={0x24000,0x26000,0x28000,0x2a000,0x4000,0x6000},
	.lm={0x44000,0x45000,0x46000,0x47000,0x48000,0x49000},
	.lm_id={0,1,2,3,4,5},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1,DPU_SSPP_DMA2,DPU_SSPP_DMA3,
		DPU_SSPP_VIG0,DPU_SSPP_VIG1},
	.intf={0x34000,0x35000,0x36000,0x37000},
	.intf_type={DPU_INTF_DP,DPU_INTF_DSI,DPU_INTF_DSI,DPU_INTF_DP},
	.intf_ports = (const uint8_t[]){2, 0, 1, 2},
	.maximum_offset=0x49028,
};

const qcom_dpu_variant dpu_v10_0_sm8650={
	.name="SM8650",
	.core_major=10,
	.core_minor=0,
	.pipe_count=6,
	.intf_count=4,
	.ctl={0x15000,0x16000,0x17000,0x18000,0x19000,0x1a000},
	.sspp={0x24000,0x26000,0x28000,0x2a000,0x4000,0x6000},
	.lm={0x44000,0x45000,0x46000,0x47000,0x48000,0x49000},
	.lm_id={0,1,2,3,4,5},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1,DPU_SSPP_DMA2,DPU_SSPP_DMA3,
		DPU_SSPP_VIG0,DPU_SSPP_VIG1},
	.intf={0x34000,0x35000,0x36000,0x37000},
	.intf_type={DPU_INTF_DP,DPU_INTF_DSI,DPU_INTF_DSI,DPU_INTF_DP},
	.intf_ports = (const uint8_t[]){2, 0, 1, 2},
	.maximum_offset=0x49028,
};

const qcom_dpu_variant dpu_v12_0_sm8750={
	.mixers=&sm8750_mixers,
	.perf = &sm8750_perf,
	.name="SM8750",
	.fetch = &dpu_fetch_sm8750,
	.core_major=12,
	.core_minor=0,
	.pipe_count=6,
	.intf_count=4,
	.ctl={0x15000,0x16000,0x17000,0x18000,0x19000,0x1a000},
	.sspp={0x24000,0x26000,0x28000,0x2a000,0x4000,0x6000},
	.lm={0x44000,0x45000,0x46000,0x47000,0x48000,0x49000,0x4a000,0x4b000},
	.lm_id={0,1,2,3,4,5,6,7},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1,DPU_SSPP_DMA2,DPU_SSPP_DMA3,
		DPU_SSPP_VIG0,DPU_SSPP_VIG1},
	.multirect_sspp_mask = BIT(DPU_SSPP_DMA0) | BIT(DPU_SSPP_DMA1) |
		BIT(DPU_SSPP_DMA2) | BIT(DPU_SSPP_DMA3) |
		BIT(DPU_SSPP_VIG0) | BIT(DPU_SSPP_VIG1),
	.cdp_sspp_mask = BIT(DPU_SSPP_DMA0) | BIT(DPU_SSPP_DMA1) |
		BIT(DPU_SSPP_DMA2) | BIT(DPU_SSPP_DMA3),
	.pingpong={0x69000,0x6a000,0x6b000,0x6c000,0x6d000,0x6e000,
		0x6f000,0x70000},
	.pingpong_ids = (const uint8_t[]) { 0, 1, 2, 3, 4, 5 },
	.irq_banks = dpu_irq_banks_intf,
	.pingpong_done = (const struct dpu_irq[]) {
		{ DPU_IRQ_TOP0, 8 }, { DPU_IRQ_TOP0, 9 },
		{ DPU_IRQ_TOP0, 10 }, { DPU_IRQ_TOP0, 11 },
		{ DPU_IRQ_TOP2, 30 }, { DPU_IRQ_TOP2, 31 },
	},
	.intf_vsync = (const struct dpu_irq[]) {
		{ DPU_IRQ_TOP0, 25 }, { DPU_IRQ_TOP0, 27 },
		{ DPU_IRQ_TOP0, 29 }, { DPU_IRQ_TOP0, 31 },
	},
	.intf_underrun = (const struct dpu_irq[]) {
		{ DPU_IRQ_TOP0, 24 }, { DPU_IRQ_TOP0, 26 },
		{ DPU_IRQ_TOP0, 28 }, { DPU_IRQ_TOP0, 30 },
	},
	.intf_rdptr = (const struct dpu_irq[]) {
		{ DPU_IRQ_NONE, 0 }, { DPU_IRQ_INTF1_TE, 2 },
		{ DPU_IRQ_INTF2_TE, 2 }, { DPU_IRQ_NONE, 0 },
	},
	.te_location = DPU_TE_INTF,
	.te_sources = BIT(0) | BIT(1) | BIT(2) | BIT(15),
	.te_timer_rate = 19200000,
	.dsc_wide_bus = true,
	.dsc_base=0x80000,
	.dsc_stride=0x1000,
	.dsc_count=8,
	.intf={0x34000,0x35000,0x36000,0x37000},
	.intf_type={DPU_INTF_DP,DPU_INTF_DSI,DPU_INTF_DSI,DPU_INTF_DP},
	.intf_ports = (const uint8_t[]){2, 0, 1, 2},
	.maximum_offset=0x83f90,
	.split_display=true,
	.dsc_native_42x = true,
};
