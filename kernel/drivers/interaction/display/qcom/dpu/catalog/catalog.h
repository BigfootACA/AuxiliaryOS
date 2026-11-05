/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_QCOM_DPU_CATALOG_CATALOG_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_QCOM_DPU_CATALOG_CATALOG_H

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include"../catalog-types.h"

extern const qcom_dpu_variant dpu_v12_4_eliza;
extern const qcom_dpu_variant dpu_v12_2_glymur;
extern const qcom_dpu_variant dpu_v13_0_kaanapali;
extern const qcom_dpu_variant dpu_v1_15_msm8917;
extern const qcom_dpu_variant dpu_v1_14_msm8937;
extern const qcom_dpu_variant dpu_v1_16_msm8953;
extern const qcom_dpu_variant dpu_v1_7_msm8996;
extern const qcom_dpu_variant dpu_v3_0_msm8998;
extern const qcom_dpu_variant dpu_v6_5_qcm2290;
extern const qcom_dpu_variant dpu_v8_4_sa8775p;
extern const qcom_dpu_variant dpu_v9_1_sar2130p;
extern const qcom_dpu_variant dpu_v3_3_sdm630;
extern const qcom_dpu_variant dpu_v3_2_sdm660;
extern const qcom_dpu_variant dpu_v4_1_sdm670;
extern const qcom_dpu_variant dpu_v4_0_sdm845;
extern const qcom_dpu_variant dpu_v4_0_sdm845_downstream;
extern const qcom_dpu_variant dpu_v6_2_sc7180;
extern const qcom_dpu_variant dpu_v7_2_sc7280;
extern const qcom_dpu_variant dpu_v5_1_sc8180x;
extern const qcom_dpu_variant dpu_v8_0_sc8280xp;
extern const qcom_dpu_variant dpu_v6_3_sm6115;
extern const qcom_dpu_variant dpu_v5_4_sm6125;
extern const qcom_dpu_variant dpu_v5_3_sm6150;
extern const qcom_dpu_variant dpu_v6_4_sm6350;
extern const qcom_dpu_variant dpu_v6_9_sm6375;
extern const qcom_dpu_variant dpu_v5_2_sm7150;
extern const qcom_dpu_variant dpu_v5_0_sm8150;
extern const qcom_dpu_variant dpu_v6_0_sm8250;
extern const qcom_dpu_variant dpu_v7_0_sm8350;
extern const qcom_dpu_variant dpu_v8_1_sm8450;
extern const qcom_dpu_variant dpu_v9_0_sm8550;
extern const qcom_dpu_variant dpu_v10_0_sm8650;
extern const qcom_dpu_variant dpu_v12_0_sm8750;
extern const struct dpu_irq_regs dpu_irq_banks_legacy[DPU_IRQ_BANK_COUNT];
extern const struct dpu_irq_regs dpu_irq_banks_intf[DPU_IRQ_BANK_COUNT];
extern const struct dpu_irq dpu_pp_done_legacy[4];
extern const struct dpu_irq dpu_pp_rdptr_legacy[4];
extern const struct dpu_irq dpu_pp_done_intf[6];
extern const struct dpu_irq dpu_intf_vsync[4];
extern const struct dpu_irq dpu_intf_underrun[4];
extern const struct dpu_irq dpu_intf_rdptr[4];
extern const qcom_dpu_variant dpu_v9_2_x1e80100;
extern const of_match qcom_dpu_of_match[];

#endif
