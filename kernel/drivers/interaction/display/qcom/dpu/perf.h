/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _QCOM_DPU_PERF_H
#define _QCOM_DPU_PERF_H

#include <kernel/interaction/display/display.h>

struct dpu_perf_cfg {
	uint32_t bandwidth_margin;
	uint32_t clock_margin;
	uint32_t prefill_lines;
	uint32_t min_dram_kbps;
	uint32_t max_bandwidth_kbps;
	uint32_t max_mixer_width;
	bool has_3d_merge;
};

struct dpu_perf_demand {
	uint64_t bytes_per_second;
	uint64_t core_hz;
	uint64_t full_core_hz;
};

extern int dpu_perf_calculate(const struct dpu_perf_cfg *cfg,
			       const display_timing *mode, unsigned int mixers,
			       uint64_t maximum_rate, uint32_t source_width,
			       uint32_t source_height, uint32_t destination_height,
			       uint32_t bytes, struct dpu_perf_demand *out);

#endif
