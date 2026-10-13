/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QMP_COMBO_DATA_SM8350_GLYMUR_CONFIGS_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QMP_COMBO_DATA_SM8350_GLYMUR_CONFIGS_H

#include"sar2130p-sm8250-configs.h"

static const struct qmp_phy_cfg sm8350_usb3dpphy_cfg = {
	.offsets  = &qmp_combo_offsets_v3,

	.serdes_tbl  = sm8150_usb3_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(sm8150_usb3_serdes_tbl),
	.tx_tbl   = sm8350_usb3_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(sm8350_usb3_tx_tbl),
	.rx_tbl   = sm8350_usb3_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(sm8350_usb3_rx_tbl),
	.pcs_tbl  = sm8350_usb3_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(sm8350_usb3_pcs_tbl),
	.pcs_usb_tbl  = sm8350_usb3_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(sm8350_usb3_pcs_usb_tbl),

	.dp_serdes_tbl  = qmp_v4_dp_serdes_tbl,
	.dp_serdes_tbl_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl),
	.dp_tx_tbl  = qmp_v5_dp_tx_tbl,
	.dp_tx_tbl_num  = ARRAY_SIZE(qmp_v5_dp_tx_tbl),

	.serdes_tbl_rbr  = qmp_v4_dp_serdes_tbl_rbr,
	.serdes_tbl_rbr_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl_rbr),
	.serdes_tbl_hbr  = qmp_v4_dp_serdes_tbl_hbr,
	.serdes_tbl_hbr_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl_hbr),
	.serdes_tbl_hbr2 = qmp_v4_dp_serdes_tbl_hbr2,
	.serdes_tbl_hbr2_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl_hbr2),
	.serdes_tbl_hbr3 = qmp_v4_dp_serdes_tbl_hbr3,
	.serdes_tbl_hbr3_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl_hbr3),

	.swing_hbr_rbr  = &qmp_dp_v4_voltage_swing_hbr_rbr,
	.pre_emphasis_hbr_rbr = &qmp_dp_v4_pre_emphasis_hbr_rbr,
	.swing_hbr3_hbr2 = &qmp_dp_v3_voltage_swing_hbr3_hbr2,
	.pre_emphasis_hbr3_hbr2 = &qmp_dp_v4_pre_emphasis_hbr3_hbr2,

	.dp_aux_init  = qmp_v4_dp_aux_init,
	.configure_dp_tx = qmp_v4_configure_dp_tx,
	.configure_dp_clocks = qmp_v3_configure_dp_clocks,
	.configure_dp_phy = qmp_v4_configure_dp_phy,
	.calibrate_dp_phy = qmp_v4_calibrate_dp_phy,

	.reset_list  = msm8996_usb3phy_reset_l,
	.num_resets  = ARRAY_SIZE(msm8996_usb3phy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v45_usb3phy_regs_layout,

	.has_pwrdn_delay = true,
};

static const struct qmp_phy_cfg sm8550_usb3dpphy_cfg = {
	.offsets  = &qmp_combo_offsets_v3,

	.serdes_tbl  = sm8550_usb3_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(sm8550_usb3_serdes_tbl),
	.tx_tbl   = sm8550_usb3_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(sm8550_usb3_tx_tbl),
	.rx_tbl   = sm8550_usb3_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(sm8550_usb3_rx_tbl),
	.pcs_tbl  = sm8550_usb3_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(sm8550_usb3_pcs_tbl),
	.pcs_usb_tbl  = sm8550_usb3_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(sm8550_usb3_pcs_usb_tbl),

	.dp_serdes_tbl  = qmp_v6_dp_serdes_tbl,
	.dp_serdes_tbl_num = ARRAY_SIZE(qmp_v6_dp_serdes_tbl),
	.dp_tx_tbl  = qmp_v6_dp_tx_tbl,
	.dp_tx_tbl_num  = ARRAY_SIZE(qmp_v6_dp_tx_tbl),

	.serdes_tbl_rbr  = qmp_v6_dp_serdes_tbl_rbr,
	.serdes_tbl_rbr_num = ARRAY_SIZE(qmp_v6_dp_serdes_tbl_rbr),
	.serdes_tbl_hbr  = qmp_v6_dp_serdes_tbl_hbr,
	.serdes_tbl_hbr_num = ARRAY_SIZE(qmp_v6_dp_serdes_tbl_hbr),
	.serdes_tbl_hbr2 = qmp_v6_dp_serdes_tbl_hbr2,
	.serdes_tbl_hbr2_num = ARRAY_SIZE(qmp_v6_dp_serdes_tbl_hbr2),
	.serdes_tbl_hbr3 = qmp_v6_dp_serdes_tbl_hbr3,
	.serdes_tbl_hbr3_num = ARRAY_SIZE(qmp_v6_dp_serdes_tbl_hbr3),

	.swing_hbr_rbr  = &qmp_dp_v5_voltage_swing_hbr_rbr,
	.pre_emphasis_hbr_rbr = &qmp_dp_v6_pre_emphasis_hbr_rbr,
	.swing_hbr3_hbr2 = &qmp_dp_v5_voltage_swing_hbr3_hbr2,
	.pre_emphasis_hbr3_hbr2 = &qmp_dp_v5_pre_emphasis_hbr3_hbr2,

	.dp_aux_init  = qmp_v4_dp_aux_init,
	.configure_dp_tx = qmp_v4_configure_dp_tx,
	.configure_dp_clocks = qmp_v3_configure_dp_clocks,
	.configure_dp_phy = qmp_v4_configure_dp_phy,
	.calibrate_dp_phy = qmp_v4_calibrate_dp_phy,

	.regs   = qmp_v6_usb3phy_regs_layout,
	.reset_list  = msm8996_usb3phy_reset_l,
	.num_resets  = ARRAY_SIZE(msm8996_usb3phy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
};

static const struct qmp_phy_cfg sm8650_usb3dpphy_cfg = {
	.offsets  = &qmp_combo_offsets_v3,

	.serdes_tbl  = sm8550_usb3_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(sm8550_usb3_serdes_tbl),
	.tx_tbl   = sm8550_usb3_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(sm8550_usb3_tx_tbl),
	.rx_tbl   = sm8550_usb3_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(sm8550_usb3_rx_tbl),
	.pcs_tbl  = sm8550_usb3_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(sm8550_usb3_pcs_tbl),
	.pcs_usb_tbl  = sm8550_usb3_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(sm8550_usb3_pcs_usb_tbl),

	.dp_serdes_tbl  = qmp_v6_dp_serdes_tbl,
	.dp_serdes_tbl_num = ARRAY_SIZE(qmp_v6_dp_serdes_tbl),
	.dp_tx_tbl  = qmp_v6_dp_tx_tbl,
	.dp_tx_tbl_num  = ARRAY_SIZE(qmp_v6_dp_tx_tbl),

	.serdes_tbl_rbr  = qmp_v6_dp_serdes_tbl_rbr,
	.serdes_tbl_rbr_num = ARRAY_SIZE(qmp_v6_dp_serdes_tbl_rbr),
	.serdes_tbl_hbr  = qmp_v6_dp_serdes_tbl_hbr,
	.serdes_tbl_hbr_num = ARRAY_SIZE(qmp_v6_dp_serdes_tbl_hbr),
	.serdes_tbl_hbr2 = qmp_v6_dp_serdes_tbl_hbr2,
	.serdes_tbl_hbr2_num = ARRAY_SIZE(qmp_v6_dp_serdes_tbl_hbr2),
	.serdes_tbl_hbr3 = qmp_v6_dp_serdes_tbl_hbr3,
	.serdes_tbl_hbr3_num = ARRAY_SIZE(qmp_v6_dp_serdes_tbl_hbr3),

	.swing_hbr_rbr  = &qmp_dp_v6_voltage_swing_hbr_rbr,
	.pre_emphasis_hbr_rbr = &qmp_dp_v6_pre_emphasis_hbr_rbr,
	.swing_hbr3_hbr2 = &qmp_dp_v5_voltage_swing_hbr3_hbr2,
	.pre_emphasis_hbr3_hbr2 = &qmp_dp_v5_pre_emphasis_hbr3_hbr2,

	.dp_aux_init  = qmp_v4_dp_aux_init,
	.configure_dp_tx = qmp_v4_configure_dp_tx,
	.configure_dp_clocks = qmp_v3_configure_dp_clocks,
	.configure_dp_phy = qmp_v4_configure_dp_phy,
	.calibrate_dp_phy = qmp_v4_calibrate_dp_phy,

	.regs   = qmp_v6_usb3phy_regs_layout,
	.reset_list  = msm8996_usb3phy_reset_l,
	.num_resets  = ARRAY_SIZE(msm8996_usb3phy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
};

static const struct qmp_phy_cfg sm8750_usb3dpphy_cfg = {
	.offsets  = &qmp_combo_offsets_v8,

	.serdes_tbl  = sm8750_usb3_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(sm8750_usb3_serdes_tbl),
	.tx_tbl   = sm8750_usb3_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(sm8750_usb3_tx_tbl),
	.rx_tbl   = sm8750_usb3_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(sm8750_usb3_rx_tbl),
	.pcs_tbl  = sm8750_usb3_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(sm8750_usb3_pcs_tbl),
	.pcs_usb_tbl  = sm8750_usb3_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(sm8750_usb3_pcs_usb_tbl),

	.dp_serdes_tbl  = qmp_v6_dp_serdes_tbl,
	.dp_serdes_tbl_num = ARRAY_SIZE(qmp_v6_dp_serdes_tbl),
	.dp_tx_tbl  = qmp_v6_dp_tx_tbl,
	.dp_tx_tbl_num  = ARRAY_SIZE(qmp_v6_dp_tx_tbl),

	.serdes_tbl_rbr  = qmp_v6_dp_serdes_tbl_rbr,
	.serdes_tbl_rbr_num = ARRAY_SIZE(qmp_v6_dp_serdes_tbl_rbr),
	.serdes_tbl_hbr  = qmp_v6_dp_serdes_tbl_hbr,
	.serdes_tbl_hbr_num = ARRAY_SIZE(qmp_v6_dp_serdes_tbl_hbr),
	.serdes_tbl_hbr2 = qmp_v6_dp_serdes_tbl_hbr2,
	.serdes_tbl_hbr2_num = ARRAY_SIZE(qmp_v6_dp_serdes_tbl_hbr2),
	.serdes_tbl_hbr3 = qmp_v6_dp_serdes_tbl_hbr3,
	.serdes_tbl_hbr3_num = ARRAY_SIZE(qmp_v6_dp_serdes_tbl_hbr3),

	.swing_hbr_rbr  = &qmp_dp_v6_voltage_swing_hbr_rbr,
	.pre_emphasis_hbr_rbr = &qmp_dp_v6_pre_emphasis_hbr_rbr,
	.swing_hbr3_hbr2 = &qmp_dp_v5_voltage_swing_hbr3_hbr2,
	.pre_emphasis_hbr3_hbr2 = &qmp_dp_v5_pre_emphasis_hbr3_hbr2,

	.dp_aux_init  = qmp_v4_dp_aux_init,
	.configure_dp_tx = qmp_v4_configure_dp_tx,
	.configure_dp_clocks = qmp_v3_configure_dp_clocks,
	.configure_dp_phy = qmp_v4_configure_dp_phy,
	.calibrate_dp_phy = qmp_v4_calibrate_dp_phy,

	.regs   = qmp_v8_usb3phy_regs_layout,
	.reset_list  = msm8996_usb3phy_reset_l,
	.num_resets  = ARRAY_SIZE(msm8996_usb3phy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
};

static const struct qmp_phy_cfg glymur_usb3dpphy_cfg = {
	.offsets  = &qmp_combo_usb43dp_offsets_v8,

	.serdes_tbl  = glymur_usb43dp_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(glymur_usb43dp_serdes_tbl),
	.tx_tbl   = glymur_usb43dp_lalb_tbl,
	.tx_tbl_num  = ARRAY_SIZE(glymur_usb43dp_lalb_tbl),
	.pcs_tbl  = glymur_usb43dp_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(glymur_usb43dp_pcs_tbl),
	.pcs_usb_tbl  = glymur_usb43dp_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(glymur_usb43dp_pcs_usb_tbl),
	.pcs_misc_tbl  = glymur_usb43dp_pcs_misc_tbl,
	.pcs_misc_tbl_num = ARRAY_SIZE(glymur_usb43dp_pcs_misc_tbl),

	.dp_serdes_tbl  = qmp_v8_dp_serdes_tbl,
	.dp_serdes_tbl_num = ARRAY_SIZE(qmp_v8_dp_serdes_tbl),
	.dp_tx_tbl  = qmp_v8_n3p_dp_tx_tbl,
	.dp_tx_tbl_num  = ARRAY_SIZE(qmp_v8_n3p_dp_tx_tbl),

	.serdes_tbl_rbr  = qmp_v8_dp_serdes_tbl_rbr,
	.serdes_tbl_rbr_num = ARRAY_SIZE(qmp_v8_dp_serdes_tbl_rbr),
	.serdes_tbl_hbr  = qmp_v8_dp_serdes_tbl_hbr,
	.serdes_tbl_hbr_num = ARRAY_SIZE(qmp_v8_dp_serdes_tbl_hbr),
	.serdes_tbl_hbr2 = qmp_v8_dp_serdes_tbl_hbr2,
	.serdes_tbl_hbr2_num = ARRAY_SIZE(qmp_v8_dp_serdes_tbl_hbr2),
	.serdes_tbl_hbr3 = qmp_v8_dp_serdes_tbl_hbr3,
	.serdes_tbl_hbr3_num = ARRAY_SIZE(qmp_v8_dp_serdes_tbl_hbr3),

	.swing_hbr_rbr  = &qmp_dp_v6_voltage_swing_hbr_rbr,
	.pre_emphasis_hbr_rbr = &qmp_dp_v6_pre_emphasis_hbr_rbr,
	.swing_hbr3_hbr2 = &qmp_dp_v5_voltage_swing_hbr3_hbr2,
	.pre_emphasis_hbr3_hbr2 = &qmp_dp_v5_pre_emphasis_hbr3_hbr2,

	.dp_aux_init  = qmp_v8_dp_aux_init,
	.configure_dp_tx = qmp_v4_configure_dp_tx,
	.configure_dp_clocks = qmp_v8_configure_dp_clocks,
	.configure_dp_phy = qmp_v8_configure_dp_phy,
	.calibrate_dp_phy = qmp_v4_calibrate_dp_phy,

	.regs   = qmp_v8_n3_usb43dpphy_regs_layout,
	.reset_list  = msm8996_usb3phy_reset_l,
	.num_resets  = ARRAY_SIZE(msm8996_usb3phy_reset_l),
	.vreg_list  = qmp_phy_vreg_refgen,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_refgen),
};

#endif
