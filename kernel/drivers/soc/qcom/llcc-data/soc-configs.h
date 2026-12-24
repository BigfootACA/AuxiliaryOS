/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_SOC_QCOM_LLCC_DATA_SOC_CONFIGS_H
#define KERNEL_DRIVERS_SOC_QCOM_LLCC_DATA_SOC_CONFIGS_H

#include"../llcc/llcc-internal.h"
#include"eliza.h"
#include"glymur.h"
#include"hawi.h"
#include"ipq5424-kaanapali.h"
#include"qcs615-qdu1000-x1e80100.h"
#include"register-layouts.h"
#include"sa8775p-sar1130p.h"
#include"sar2130p-sc7280.h"
#include"sc8180x-sc8280xp-sdm670.h"
#include"sdm845.h"
#include"sm6350-sm8150.h"
#include"sm8250-sm8350.h"
#include"sm8450-sm8550.h"
#include"sm8650-sm8750.h"

static const struct qcom_llcc_config kaanapali_cfg[] = {
	{
		.sct_data=kaanapali_data,
		.size=ARRAY_SIZE(kaanapali_data),
		.reg_offset=llcc_v6_reg_offset,
		.edac_reg_offset = &llcc_v6_edac_reg_offset,
	},
};

static const struct qcom_llcc_config glymur_cfg[] = {
	{
		.sct_data=glymur_data,
		.size=ARRAY_SIZE(glymur_data),
		.reg_offset=llcc_v6_reg_offset,
		.edac_reg_offset = &llcc_v2_1_edac_reg_offset,
		.no_edac=true,
	},
};

static const struct qcom_llcc_config qcs615_cfg[] = {
	{
		.sct_data=qcs615_data,
		.size=ARRAY_SIZE(qcs615_data),
		.reg_offset=llcc_v1_reg_offset,
		.edac_reg_offset = &llcc_v1_edac_reg_offset,
	},
};

static const struct qcom_llcc_config qcs8300_cfg[] = {
	{
		.sct_data=qcs8300_data,
		.size=ARRAY_SIZE(qcs8300_data),
		.reg_offset=llcc_v2_1_reg_offset,
		.edac_reg_offset = &llcc_v2_1_edac_reg_offset,
		.num_banks=4,
	},
};

static const struct qcom_llcc_config qdu1000_cfg[] = {
	{
		.sct_data=qdu1000_data_8ch,
		.size=ARRAY_SIZE(qdu1000_data_8ch),
		.reg_offset=llcc_v2_1_reg_offset,
		.edac_reg_offset = &llcc_v2_1_edac_reg_offset,
	},
	{
		.sct_data=qdu1000_data_4ch,
		.size=ARRAY_SIZE(qdu1000_data_4ch),
		.reg_offset=llcc_v2_1_reg_offset,
		.edac_reg_offset = &llcc_v2_1_edac_reg_offset,
	},
	{
		.sct_data=qdu1000_data_4ch,
		.size=ARRAY_SIZE(qdu1000_data_4ch),
		.reg_offset=llcc_v2_1_reg_offset,
		.edac_reg_offset = &llcc_v2_1_edac_reg_offset,
	},
	{
		.sct_data=qdu1000_data_2ch,
		.size=ARRAY_SIZE(qdu1000_data_2ch),
		.reg_offset=llcc_v2_1_reg_offset,
		.edac_reg_offset = &llcc_v2_1_edac_reg_offset,
	},
};

static const struct qcom_llcc_config ipq5424_cfg[] = {
	{
		.sct_data=ipq5424_data,
		.size=ARRAY_SIZE(ipq5424_data),
		.reg_offset=llcc_v2_1_reg_offset,
		.edac_reg_offset = &llcc_v2_1_edac_reg_offset,
		.no_broadcast_register = true,
	},
};

static const struct qcom_llcc_config sa8775p_cfg[] = {
	{
		.sct_data=sa8775p_data,
		.size=ARRAY_SIZE(sa8775p_data),
		.reg_offset=llcc_v2_1_reg_offset,
		.edac_reg_offset = &llcc_v2_1_edac_reg_offset,
	},
};

static const struct qcom_llcc_config sar1130p_cfg[] = {
	{
		.sct_data=sar1130p_data,
		.size=ARRAY_SIZE(sar1130p_data),
		.reg_offset=llcc_v2_1_reg_offset,
		.edac_reg_offset = &llcc_v2_1_edac_reg_offset,
		.max_cap_shift=14,
		.num_banks=2,
	},
};

static const struct qcom_llcc_config sar2130p_cfg[] = {
	{
		.sct_data=sar2130p_data,
		.size=ARRAY_SIZE(sar2130p_data),
		.reg_offset=llcc_v2_1_reg_offset,
		.edac_reg_offset = &llcc_v2_1_edac_reg_offset,
		.max_cap_shift=14,
		.num_banks=2,
	},
};

static const struct qcom_llcc_config sc7180_cfg[] = {
	{
		.sct_data=sc7180_data,
		.size=ARRAY_SIZE(sc7180_data),
		.reg_offset=llcc_v1_reg_offset,
		.edac_reg_offset = &llcc_v1_edac_reg_offset,
	},
};

static const struct qcom_llcc_config sc7280_cfg[] = {
	{
		.sct_data=sc7280_data,
		.size=ARRAY_SIZE(sc7280_data),
		.reg_offset=llcc_v1_reg_offset,
		.edac_reg_offset = &llcc_v1_edac_reg_offset,
	},
};

static const struct qcom_llcc_config sc8180x_cfg[] = {
	{
		.sct_data=sc8180x_data,
		.size=ARRAY_SIZE(sc8180x_data),
		.reg_offset=llcc_v1_reg_offset,
		.edac_reg_offset = &llcc_v1_edac_reg_offset,
	},
};

static const struct qcom_llcc_config sc8280xp_cfg[] = {
	{
		.sct_data=sc8280xp_data,
		.size=ARRAY_SIZE(sc8280xp_data),
		.reg_offset=llcc_v1_reg_offset,
		.edac_reg_offset = &llcc_v1_edac_reg_offset,
	},
};

static const struct qcom_llcc_config sdm670_cfg[] = {
	{
		.sct_data=sdm670_data,
		.size=ARRAY_SIZE(sdm670_data),
		.skip_llcc_cfg=true,
		.reg_offset=llcc_v1_reg_offset,
		.edac_reg_offset = &llcc_v1_edac_reg_offset,
		.no_edac=true,
	},
};

static const struct qcom_llcc_config sdm845_cfg[] = {
	{
		.sct_data=sdm845_data,
		.size=ARRAY_SIZE(sdm845_data),
		.skip_llcc_cfg=true,
		.reg_offset=llcc_v1_reg_offset,
		.edac_reg_offset = &llcc_v1_edac_reg_offset,
		.no_edac=true,
	},
};

static const struct qcom_llcc_config sm6350_cfg[] = {
	{
		.sct_data=sm6350_data,
		.size=ARRAY_SIZE(sm6350_data),
		.reg_offset=llcc_v1_reg_offset,
		.edac_reg_offset = &llcc_v1_edac_reg_offset,
	},
};

static const struct qcom_llcc_config sm7150_cfg[] = {
	{
		.sct_data=sm7150_data,
		.size=ARRAY_SIZE(sm7150_data),
		.reg_offset=llcc_v1_reg_offset,
		.edac_reg_offset = &llcc_v1_edac_reg_offset,
	},
};

static const struct qcom_llcc_config sm8150_cfg[] = {
	{
		.sct_data=sm8150_data,
		.size=ARRAY_SIZE(sm8150_data),
		.reg_offset=llcc_v1_reg_offset,
		.edac_reg_offset = &llcc_v1_edac_reg_offset,
	},
};

static const struct qcom_llcc_config sm8250_cfg[] = {
	{
		.sct_data=sm8250_data,
		.size=ARRAY_SIZE(sm8250_data),
		.reg_offset=llcc_v1_reg_offset,
		.edac_reg_offset = &llcc_v1_edac_reg_offset,
	},
};

static const struct qcom_llcc_config sm8350_cfg[] = {
	{
		.sct_data=sm8350_data,
		.size=ARRAY_SIZE(sm8350_data),
		.reg_offset=llcc_v1_reg_offset,
		.edac_reg_offset = &llcc_v1_edac_reg_offset,
	},
};

static const struct qcom_llcc_config sm8450_cfg[] = {
	{
		.sct_data=sm8450_data,
		.size=ARRAY_SIZE(sm8450_data),
		.reg_offset=llcc_v2_1_reg_offset,
		.edac_reg_offset = &llcc_v2_1_edac_reg_offset,
	},
};

static const struct qcom_llcc_config sm8550_cfg[] = {
	{
		.sct_data=sm8550_data,
		.size=ARRAY_SIZE(sm8550_data),
		.reg_offset=llcc_v2_1_reg_offset,
		.edac_reg_offset = &llcc_v2_1_edac_reg_offset,
	},
};

static const struct qcom_llcc_config sm8650_cfg[] = {
	{
		.sct_data=sm8650_data,
		.size=ARRAY_SIZE(sm8650_data),
		.reg_offset=llcc_v2_1_reg_offset,
		.edac_reg_offset = &llcc_v2_1_edac_reg_offset,
	},
};

static const struct qcom_llcc_config sm8750_cfg[] = {
	{
		.sct_data=sm8750_data,
		.size=ARRAY_SIZE(sm8750_data),
		.cache_kb=8192,
		.skip_llcc_cfg=false,
		.reg_offset=llcc_v6_reg_offset,
		.edac_reg_offset = &llcc_v6_edac_reg_offset,
	},
};

static const struct qcom_llcc_config x1e80100_cfg[] = {
	{
		.sct_data=x1e80100_data,
		.size=ARRAY_SIZE(x1e80100_data),
		.reg_offset=llcc_v2_1_reg_offset,
		.edac_reg_offset = &llcc_v2_1_edac_reg_offset,
		.irq_configured = true,
	},
};

static const struct qcom_sct_config kaanapali_cfgs = {
	.llcc_config=kaanapali_cfg,
	.num_config=ARRAY_SIZE(kaanapali_cfg),
};

static const struct qcom_sct_config glymur_cfgs = {
	.llcc_config=glymur_cfg,
	.num_config=ARRAY_SIZE(glymur_cfg),
};

static const struct qcom_sct_config qcs615_cfgs = {
	.llcc_config=qcs615_cfg,
	.num_config=ARRAY_SIZE(qcs615_cfg),
};

static const struct qcom_sct_config qcs8300_cfgs = {
	.llcc_config=qcs8300_cfg,
	.num_config=ARRAY_SIZE(qcs8300_cfg),
};

static const struct qcom_sct_config qdu1000_cfgs = {
	.llcc_config=qdu1000_cfg,
	.num_config=ARRAY_SIZE(qdu1000_cfg),
};

static const struct qcom_sct_config ipq5424_cfgs = {
	.llcc_config=ipq5424_cfg,
	.num_config=ARRAY_SIZE(ipq5424_cfg),
};

static const struct qcom_sct_config sa8775p_cfgs = {
	.llcc_config=sa8775p_cfg,
	.num_config=ARRAY_SIZE(sa8775p_cfg),
};

static const struct qcom_sct_config sar1130p_cfgs = {
	.llcc_config=sar1130p_cfg,
	.num_config=ARRAY_SIZE(sar1130p_cfg),
};

static const struct qcom_sct_config sar2130p_cfgs = {
	.llcc_config=sar2130p_cfg,
	.num_config=ARRAY_SIZE(sar2130p_cfg),
};

static const struct qcom_sct_config sc7180_cfgs = {
	.llcc_config=sc7180_cfg,
	.num_config=ARRAY_SIZE(sc7180_cfg),
};

static const struct qcom_sct_config sc7280_cfgs = {
	.llcc_config=sc7280_cfg,
	.num_config=ARRAY_SIZE(sc7280_cfg),
};

static const struct qcom_sct_config sc8180x_cfgs = {
	.llcc_config=sc8180x_cfg,
	.num_config=ARRAY_SIZE(sc8180x_cfg),
};

static const struct qcom_sct_config sc8280xp_cfgs = {
	.llcc_config=sc8280xp_cfg,
	.num_config=ARRAY_SIZE(sc8280xp_cfg),
};

static const struct qcom_sct_config sdm670_cfgs = {
	.llcc_config=sdm670_cfg,
	.num_config=ARRAY_SIZE(sdm670_cfg),
};

static const struct qcom_sct_config sdm845_cfgs = {
	.llcc_config=sdm845_cfg,
	.num_config=ARRAY_SIZE(sdm845_cfg),
};

static const struct qcom_sct_config sm6350_cfgs = {
	.llcc_config=sm6350_cfg,
	.num_config=ARRAY_SIZE(sm6350_cfg),
};

static const struct qcom_sct_config sm7150_cfgs = {
	.llcc_config=sm7150_cfg,
	.num_config=ARRAY_SIZE(sm7150_cfg),
};

static const struct qcom_sct_config sm8150_cfgs = {
	.llcc_config=sm8150_cfg,
	.num_config=ARRAY_SIZE(sm8150_cfg),
};

static const struct qcom_sct_config sm8250_cfgs = {
	.llcc_config=sm8250_cfg,
	.num_config=ARRAY_SIZE(sm8250_cfg),
};

static const struct qcom_sct_config sm8350_cfgs = {
	.llcc_config=sm8350_cfg,
	.num_config=ARRAY_SIZE(sm8350_cfg),
};

static const struct qcom_sct_config sm8450_cfgs = {
	.llcc_config=sm8450_cfg,
	.num_config=ARRAY_SIZE(sm8450_cfg),
};

static const struct qcom_sct_config sm8550_cfgs = {
	.llcc_config=sm8550_cfg,
	.num_config=ARRAY_SIZE(sm8550_cfg),
};

static const struct qcom_sct_config sm8650_cfgs = {
	.llcc_config=sm8650_cfg,
	.num_config=ARRAY_SIZE(sm8650_cfg),
};

static const struct qcom_sct_config sm8750_cfgs = {
	.llcc_config=sm8750_cfg,
	.num_config=ARRAY_SIZE(sm8750_cfg),
};

static const struct qcom_sct_config x1e80100_cfgs = {
	.llcc_config=x1e80100_cfg,
	.num_config=ARRAY_SIZE(x1e80100_cfg),
};

#endif
