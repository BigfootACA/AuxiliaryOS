/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_QCOM_DPU_CATALOG_TYPES_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_QCOM_DPU_CATALOG_TYPES_H

#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include"../qcom-display.h"
struct dpu_perf_cfg;
struct dpu_fetch_cfg;

#define DPU_INTF_UNUSED 0U
#define DPU_INTF_DSI    QCOM_DPU_INTF_DSI
#define DPU_INTF_DP     QCOM_DPU_INTF_DP

enum dpu_sspp_id{
	DPU_SSPP_VIG0=1,
	DPU_SSPP_VIG1,
	DPU_SSPP_VIG2,
	DPU_SSPP_VIG3,
	DPU_SSPP_DMA0=9,
	DPU_SSPP_DMA1,
	DPU_SSPP_DMA2,
	DPU_SSPP_DMA3,
	DPU_SSPP_DMA4,
	DPU_SSPP_DMA5,
};

#define DPU_MAX_SOURCES 10U

struct dpu_source_cfg{
	uint32_t base;
	uint16_t max_width;
	uint16_t scaler,csc;
	uint8_t id,xin;
	bool cdp,multirect;
};

struct dpu_mixer_cfg{
	const struct dpu_source_cfg*sources;
	uint8_t source_count,mixer_count,stages;
	uint16_t stage_base,stage_stride;
};

enum dpu_irq_bank {
	DPU_IRQ_NONE,
	DPU_IRQ_TOP0,
	DPU_IRQ_TOP2,
	DPU_IRQ_INTF1_TE,
	DPU_IRQ_INTF2_TE,
	DPU_IRQ_BANK_COUNT,
};

struct dpu_irq {
	uint8_t bank;
	uint8_t bit;
};

struct dpu_irq_regs {
	uint32_t enable;
	uint32_t status;
	uint32_t clear;
};

enum dpu_te_location {
	DPU_TE_NONE,
	DPU_TE_PINGPONG,
	DPU_TE_INTF,
};

struct dpu_dsc_latency{
	uint8_t max_bpc;
	uint8_t pipeline;
	uint16_t output_width;
};

typedef struct qcom_dpu_variant{
	const char*name;
	uint32_t ctl[QCOM_DPU_MAX_PIPES];
	uint32_t sspp[QCOM_DPU_MAX_PIPES];
	uint32_t lm[QCOM_DPU_MAX_PIPES];
	uint32_t intf[9];
	uint32_t pingpong[QCOM_DPU_MAX_PIPES];
	uint8_t lm_id[QCOM_DPU_MAX_PIPES];
	uint8_t sspp_id[QCOM_DPU_MAX_PIPES];
	uint32_t multirect_sspp_mask;
	uint32_t cdp_sspp_mask;
	uint8_t intf_type[9];
	const uint8_t *pingpong_ids;
	const struct dpu_irq_regs *irq_banks;
	const struct dpu_irq *pingpong_done;
	const struct dpu_irq *pingpong_rdptr;
	const struct dpu_irq *intf_vsync;
	const struct dpu_irq *intf_underrun;
	const struct dpu_irq *intf_rdptr;
	enum dpu_te_location te_location;
	uint16_t te_sources;
	uint32_t te_timer_rate;
	const uint8_t *intf_ports;
	uint32_t dsc_base;
	uint32_t dsc_stride;
	uint8_t dsc_count;
	struct dpu_dsc_latency dsc_latency;
	uint8_t core_major;
	uint8_t core_minor;
	uint8_t pipe_count;
	uint8_t intf_count;
	uint32_t maximum_offset;
	bool split_display;
	/* Pingpong latency buffer lines; PP_PPB_FIFO_SIZE is programmed when set. */
	uint8_t ppb_lines;
	bool dsc_native_42x;
	/*
	 * Ping-pong holds PP_DSC_MODE and PP_DCE_DATA_OUT_SWAP, as Linux gives
	 * the PP DSC ops to cores before 7. A DSC 1.2 ping-pong has neither:
	 * the encoder binds itself through its own DSC_CTL input mux.
	 */
	bool pingpong_dsc;
	bool dsc_wide_bus;
	/* A command-mode handoff may keep the retained frame through INTF TE autorefresh. */
	bool cmd_handoff_autorefresh;
	const struct dpu_perf_cfg *perf;
	const struct dpu_fetch_cfg *fetch;
	const struct dpu_mixer_cfg*mixers;
}qcom_dpu_variant;

#endif
