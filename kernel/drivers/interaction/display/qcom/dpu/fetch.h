/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef QCOM_DPU_FETCH_H
#define QCOM_DPU_FETCH_H

#include "../qcom-display.h"
#include <kernel/core/regmap.h>

#define DPU_FETCH_MAX_XINS 16U
#define DPU_FETCH_MAX_LEVELS 8U

struct qcom_dpu_pipe;

struct dpu_fetch_cfg {
	uint32_t vbif_size;
	uint32_t remap_rp;
	uint32_t remap_level;
	uint32_t sspp_mask;
	uint32_t clk_ctrl;
	uint32_t clk_mask;
	uint32_t danger;
	uint32_t safe;
	uint64_t creq;
	uint8_t xin[QCOM_DPU_MAX_PIPES];
	uint8_t memtype[DPU_FETCH_MAX_XINS];
	uint8_t priority[DPU_FETCH_MAX_LEVELS];
	uint8_t xin_count;
	uint8_t level_count;
	bool qos_8level;
};

extern const struct dpu_fetch_cfg dpu_fetch_sm8750;
extern int dpu_fetch_probe(qcom_dpu *dpu);
/* A successful bind takes ownership of the regmap. */
extern int dpu_fetch_bind(qcom_dpu *dpu, regmap *vbif);
extern int dpu_fetch_prepare(struct qcom_dpu_pipe *pipe);
extern int dpu_fetch_source(qcom_dpu*dpu,uint32_t base,unsigned xin);
extern int dpu_fetch_release(qcom_dpu *dpu);

#endif
