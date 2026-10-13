/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QMP_COMBO_DATA_SAR2130P_SM8250_CONFIGS_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QMP_COMBO_DATA_SAR2130P_SM8250_CONFIGS_H

#include"x1e80100-sm8750-tables.h"

/* list of clocks required by phy */
static const char * const qmp_combo_phy_clk_l[] = {
	"aux", "cfg_ahb", "ref", "com_aux",
};

/* list of resets */
static const char * const msm8996_usb3phy_reset_l[] = {
	"phy", "common",
};

static const char * const sc7180_usb3phy_reset_l[] = {
	"phy",
};

static const struct qmp_combo_offsets qmp_combo_offsets_v3 = {
	.com  = 0x0000,
	.txa  = 0x1200,
	.rxa  = 0x1400,
	.txb  = 0x1600,
	.rxb  = 0x1800,
	.usb3_serdes = 0x1000,
	.usb3_pcs_misc = 0x1a00,
	.usb3_pcs = 0x1c00,
	.usb3_pcs_usb = 0x1f00,
	.dp_serdes = 0x2000,
	.dp_txa  = 0x2200,
	.dp_txb  = 0x2600,
	.dp_dp_phy = 0x2a00,
};

static const struct qmp_combo_offsets qmp_combo_offsets_v5 = {
	.com  = 0x0000,
	.txa  = 0x0400,
	.rxa  = 0x0600,
	.txb  = 0x0a00,
	.rxb  = 0x0c00,
	.usb3_serdes = 0x1000,
	.usb3_pcs_misc = 0x1200,
	.usb3_pcs = 0x1400,
	.usb3_pcs_usb = 0x1700,
	.dp_serdes = 0x2000,
	.dp_dp_phy = 0x2200,
};

static const struct qmp_combo_offsets qmp_combo_offsets_v8 = {
	.com  = 0x0000,
	.txa  = 0x1400,
	.rxa  = 0x1600,
	.txb  = 0x1800,
	.rxb  = 0x1a00,
	.usb3_serdes = 0x1000,
	.usb3_pcs_misc = 0x1c00,
	.usb3_pcs = 0x1e00,
	.usb3_pcs_aon = 0x2000,
	.usb3_pcs_usb = 0x2100,
	.dp_serdes = 0x3000,
	.dp_txa  = 0x3400,
	.dp_txb  = 0x3800,
	.dp_dp_phy = 0x3c00,
};

static const struct qmp_combo_offsets qmp_combo_usb43dp_offsets_v8 = {
	.com  = 0x0000,
	.usb3_pcs_aon = 0x0100,
	.usb3_serdes = 0x1000,
	.usb3_pcs_misc = 0x1400,
	.usb3_pcs = 0x1600,
	.usb3_pcs_usb = 0x1900,
	.dp_serdes = 0x2000,
	.dp_dp_phy = 0x2400,
	.txa  = 0x4000,
	.txb  = 0x5000,
};

static const struct qmp_phy_cfg sar2130p_usb3dpphy_cfg = {
	.offsets  = &qmp_combo_offsets_v3,

	.serdes_tbl  = sar2130p_usb3_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(sar2130p_usb3_serdes_tbl),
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
	.invert_cc_polarity     = true,
};

static const struct qmp_phy_cfg sc7180_usb3dpphy_cfg = {
	.offsets  = &qmp_combo_offsets_v3,

	.serdes_tbl  = qmp_v3_usb3_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(qmp_v3_usb3_serdes_tbl),
	.tx_tbl   = qmp_v3_usb3_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(qmp_v3_usb3_tx_tbl),
	.rx_tbl   = qmp_v3_usb3_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(qmp_v3_usb3_rx_tbl),
	.pcs_tbl  = qmp_v3_usb3_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(qmp_v3_usb3_pcs_tbl),

	.dp_serdes_tbl  = qmp_v3_dp_serdes_tbl,
	.dp_serdes_tbl_num = ARRAY_SIZE(qmp_v3_dp_serdes_tbl),
	.dp_tx_tbl  = qmp_v3_dp_tx_tbl,
	.dp_tx_tbl_num  = ARRAY_SIZE(qmp_v3_dp_tx_tbl),

	.serdes_tbl_rbr  = qmp_v3_dp_serdes_tbl_rbr,
	.serdes_tbl_rbr_num = ARRAY_SIZE(qmp_v3_dp_serdes_tbl_rbr),
	.serdes_tbl_hbr  = qmp_v3_dp_serdes_tbl_hbr,
	.serdes_tbl_hbr_num = ARRAY_SIZE(qmp_v3_dp_serdes_tbl_hbr),
	.serdes_tbl_hbr2 = qmp_v3_dp_serdes_tbl_hbr2,
	.serdes_tbl_hbr2_num = ARRAY_SIZE(qmp_v3_dp_serdes_tbl_hbr2),
	.serdes_tbl_hbr3 = qmp_v3_dp_serdes_tbl_hbr3,
	.serdes_tbl_hbr3_num = ARRAY_SIZE(qmp_v3_dp_serdes_tbl_hbr3),

	.swing_hbr_rbr  = &qmp_dp_v3_voltage_swing_hbr_rbr,
	.pre_emphasis_hbr_rbr = &qmp_dp_v3_pre_emphasis_hbr_rbr,
	.swing_hbr3_hbr2 = &qmp_dp_v3_voltage_swing_hbr3_hbr2,
	.pre_emphasis_hbr3_hbr2 = &qmp_dp_v3_pre_emphasis_hbr3_hbr2,

	.dp_aux_init  = qmp_v3_dp_aux_init,
	.configure_dp_tx = qmp_v3_configure_dp_tx,
	.configure_dp_phy = qmp_v3_configure_dp_phy,
	.calibrate_dp_phy = qmp_v3_calibrate_dp_phy,

	.reset_list  = sc7180_usb3phy_reset_l,
	.num_resets  = ARRAY_SIZE(sc7180_usb3phy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v3_usb3phy_regs_layout,

	.has_pwrdn_delay = true,
};

static const struct qmp_phy_cfg sdm845_usb3dpphy_cfg = {
	.offsets  = &qmp_combo_offsets_v3,

	.serdes_tbl  = qmp_v3_usb3_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(qmp_v3_usb3_serdes_tbl),
	.tx_tbl   = qmp_v3_usb3_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(qmp_v3_usb3_tx_tbl),
	.rx_tbl   = qmp_v3_usb3_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(qmp_v3_usb3_rx_tbl),
	.pcs_tbl  = qmp_v3_usb3_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(qmp_v3_usb3_pcs_tbl),

	.dp_serdes_tbl  = qmp_v3_dp_serdes_tbl,
	.dp_serdes_tbl_num = ARRAY_SIZE(qmp_v3_dp_serdes_tbl),
	.dp_tx_tbl  = qmp_v3_dp_tx_tbl,
	.dp_tx_tbl_num  = ARRAY_SIZE(qmp_v3_dp_tx_tbl),

	.serdes_tbl_rbr  = qmp_v3_dp_serdes_tbl_rbr,
	.serdes_tbl_rbr_num = ARRAY_SIZE(qmp_v3_dp_serdes_tbl_rbr),
	.serdes_tbl_hbr  = qmp_v3_dp_serdes_tbl_hbr,
	.serdes_tbl_hbr_num = ARRAY_SIZE(qmp_v3_dp_serdes_tbl_hbr),
	.serdes_tbl_hbr2 = qmp_v3_dp_serdes_tbl_hbr2,
	.serdes_tbl_hbr2_num = ARRAY_SIZE(qmp_v3_dp_serdes_tbl_hbr2),
	.serdes_tbl_hbr3 = qmp_v3_dp_serdes_tbl_hbr3,
	.serdes_tbl_hbr3_num = ARRAY_SIZE(qmp_v3_dp_serdes_tbl_hbr3),

	.swing_hbr_rbr  = &qmp_dp_v3_voltage_swing_hbr_rbr,
	.pre_emphasis_hbr_rbr = &qmp_dp_v3_pre_emphasis_hbr_rbr,
	.swing_hbr3_hbr2 = &qmp_dp_v3_voltage_swing_hbr3_hbr2,
	.pre_emphasis_hbr3_hbr2 = &qmp_dp_v3_pre_emphasis_hbr3_hbr2,

	.dp_aux_init  = qmp_v3_dp_aux_init,
	.configure_dp_tx = qmp_v3_configure_dp_tx,
	.configure_dp_phy = qmp_v3_configure_dp_phy,
	.calibrate_dp_phy = qmp_v3_calibrate_dp_phy,

	.reset_list  = msm8996_usb3phy_reset_l,
	.num_resets  = ARRAY_SIZE(msm8996_usb3phy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v3_usb3phy_regs_layout,

	.has_pwrdn_delay = true,
};

static const struct qmp_phy_cfg sc8180x_usb3dpphy_cfg = {
	.offsets  = &qmp_combo_offsets_v3,

	.serdes_tbl  = sm8150_usb3_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(sm8150_usb3_serdes_tbl),
	.tx_tbl   = sm8150_usb3_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(sm8150_usb3_tx_tbl),
	.rx_tbl   = sm8150_usb3_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(sm8150_usb3_rx_tbl),
	.pcs_tbl  = sm8150_usb3_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(sm8150_usb3_pcs_tbl),
	.pcs_usb_tbl  = sm8150_usb3_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(sm8150_usb3_pcs_usb_tbl),

	.dp_serdes_tbl  = qmp_v4_dp_serdes_tbl,
	.dp_serdes_tbl_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl),
	.dp_tx_tbl  = qmp_v4_dp_tx_tbl,
	.dp_tx_tbl_num  = ARRAY_SIZE(qmp_v4_dp_tx_tbl),

	.serdes_tbl_rbr  = qmp_v4_dp_serdes_tbl_rbr,
	.serdes_tbl_rbr_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl_rbr),
	.serdes_tbl_hbr  = qmp_v4_dp_serdes_tbl_hbr,
	.serdes_tbl_hbr_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl_hbr),
	.serdes_tbl_hbr2 = qmp_v4_dp_serdes_tbl_hbr2,
	.serdes_tbl_hbr2_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl_hbr2),
	.serdes_tbl_hbr3 = qmp_v4_dp_serdes_tbl_hbr3,
	.serdes_tbl_hbr3_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl_hbr3),

	.swing_hbr_rbr  = &qmp_dp_v3_voltage_swing_hbr_rbr,
	.pre_emphasis_hbr_rbr = &qmp_dp_v3_pre_emphasis_hbr_rbr,
	.swing_hbr3_hbr2 = &qmp_dp_v3_voltage_swing_hbr3_hbr2,
	.pre_emphasis_hbr3_hbr2 = &qmp_dp_v3_pre_emphasis_hbr3_hbr2,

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
	.pcs_usb_offset  = 0x300,

	.has_pwrdn_delay = true,
};

static const struct qmp_phy_cfg sc8280xp_usb43dpphy_cfg = {
	.offsets  = &qmp_combo_offsets_v5,

	.serdes_tbl  = sc8280xp_usb43dp_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(sc8280xp_usb43dp_serdes_tbl),
	.tx_tbl   = sc8280xp_usb43dp_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(sc8280xp_usb43dp_tx_tbl),
	.rx_tbl   = sc8280xp_usb43dp_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(sc8280xp_usb43dp_rx_tbl),
	.pcs_tbl  = sc8280xp_usb43dp_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(sc8280xp_usb43dp_pcs_tbl),

	.dp_serdes_tbl  = qmp_v5_dp_serdes_tbl,
	.dp_serdes_tbl_num = ARRAY_SIZE(qmp_v5_dp_serdes_tbl),
	.dp_tx_tbl  = qmp_v5_5nm_dp_tx_tbl,
	.dp_tx_tbl_num  = ARRAY_SIZE(qmp_v5_5nm_dp_tx_tbl),

	.serdes_tbl_rbr  = qmp_v4_dp_serdes_tbl_rbr,
	.serdes_tbl_rbr_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl_rbr),
	.serdes_tbl_hbr  = qmp_v4_dp_serdes_tbl_hbr,
	.serdes_tbl_hbr_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl_hbr),
	.serdes_tbl_hbr2 = qmp_v4_dp_serdes_tbl_hbr2,
	.serdes_tbl_hbr2_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl_hbr2),
	.serdes_tbl_hbr3 = qmp_v4_dp_serdes_tbl_hbr3,
	.serdes_tbl_hbr3_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl_hbr3),

	.swing_hbr_rbr  = &qmp_dp_v5_voltage_swing_hbr_rbr,
	.pre_emphasis_hbr_rbr = &qmp_dp_v5_pre_emphasis_hbr_rbr,
	.swing_hbr3_hbr2 = &qmp_dp_v5_voltage_swing_hbr3_hbr2,
	.pre_emphasis_hbr3_hbr2 = &qmp_dp_v5_pre_emphasis_hbr3_hbr2,

	.dp_aux_init  = qmp_v4_dp_aux_init,
	.configure_dp_tx = qmp_v4_configure_dp_tx,
	.configure_dp_clocks = qmp_v3_configure_dp_clocks,
	.configure_dp_phy = qmp_v4_configure_dp_phy,
	.calibrate_dp_phy = qmp_v4_calibrate_dp_phy,

	.reset_list  = msm8996_usb3phy_reset_l,
	.num_resets  = ARRAY_SIZE(msm8996_usb3phy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v5_5nm_usb3phy_regs_layout,
};

static const struct qmp_phy_cfg x1e80100_usb3dpphy_cfg = {
	.offsets  = &qmp_combo_offsets_v5,

	.serdes_tbl  = x1e80100_usb43dp_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(x1e80100_usb43dp_serdes_tbl),
	.tx_tbl   = x1e80100_usb43dp_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(x1e80100_usb43dp_tx_tbl),
	.rx_tbl   = x1e80100_usb43dp_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(x1e80100_usb43dp_rx_tbl),
	.pcs_tbl  = x1e80100_usb43dp_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(x1e80100_usb43dp_pcs_tbl),
	.pcs_usb_tbl  = x1e80100_usb43dp_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(x1e80100_usb43dp_pcs_usb_tbl),

	.dp_serdes_tbl  = qmp_v6_n4_dp_serdes_tbl,
	.dp_serdes_tbl_num = ARRAY_SIZE(qmp_v6_n4_dp_serdes_tbl),
	.dp_tx_tbl  = qmp_v6_n4_dp_tx_tbl,
	.dp_tx_tbl_num  = ARRAY_SIZE(qmp_v6_n4_dp_tx_tbl),

	.serdes_tbl_rbr  = qmp_v6_n4_dp_serdes_tbl_rbr,
	.serdes_tbl_rbr_num = ARRAY_SIZE(qmp_v6_n4_dp_serdes_tbl_rbr),
	.serdes_tbl_hbr  = qmp_v6_n4_dp_serdes_tbl_hbr,
	.serdes_tbl_hbr_num = ARRAY_SIZE(qmp_v6_n4_dp_serdes_tbl_hbr),
	.serdes_tbl_hbr2 = qmp_v6_n4_dp_serdes_tbl_hbr2,
	.serdes_tbl_hbr2_num = ARRAY_SIZE(qmp_v6_n4_dp_serdes_tbl_hbr2),
	.serdes_tbl_hbr3 = qmp_v6_n4_dp_serdes_tbl_hbr3,
	.serdes_tbl_hbr3_num = ARRAY_SIZE(qmp_v6_n4_dp_serdes_tbl_hbr3),

	.swing_hbr_rbr  = &qmp_dp_v6_voltage_swing_hbr_rbr,
	.pre_emphasis_hbr_rbr = &qmp_dp_v6_pre_emphasis_hbr_rbr,
	.swing_hbr3_hbr2 = &qmp_dp_v5_voltage_swing_hbr3_hbr2,
	.pre_emphasis_hbr3_hbr2 = &qmp_dp_v5_pre_emphasis_hbr3_hbr2,

	.dp_aux_init  = qmp_v4_dp_aux_init,
	.configure_dp_tx = qmp_v4_configure_dp_tx,
	.configure_dp_clocks = qmp_v3_configure_dp_clocks,
	.configure_dp_phy = qmp_v4_configure_dp_phy,
	.calibrate_dp_phy = qmp_v4_calibrate_dp_phy,

	.reset_list  = msm8996_usb3phy_reset_l,
	.num_resets  = ARRAY_SIZE(msm8996_usb3phy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v6_n4_usb3phy_regs_layout,
};

static const struct qmp_phy_cfg sm6350_usb3dpphy_cfg = {
	.offsets  = &qmp_combo_offsets_v3,

	.serdes_tbl  = qmp_v3_usb3_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(qmp_v3_usb3_serdes_tbl),
	.tx_tbl   = qmp_v3_usb3_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(qmp_v3_usb3_tx_tbl),
	.rx_tbl   = sm6350_usb3_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(sm6350_usb3_rx_tbl),
	.pcs_tbl  = sm6350_usb3_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(sm6350_usb3_pcs_tbl),

	.dp_serdes_tbl  = qmp_v3_dp_serdes_tbl,
	.dp_serdes_tbl_num = ARRAY_SIZE(qmp_v3_dp_serdes_tbl),
	.dp_tx_tbl  = qmp_v3_dp_tx_tbl,
	.dp_tx_tbl_num  = ARRAY_SIZE(qmp_v3_dp_tx_tbl),

	.serdes_tbl_rbr  = qmp_v3_dp_serdes_tbl_rbr,
	.serdes_tbl_rbr_num = ARRAY_SIZE(qmp_v3_dp_serdes_tbl_rbr),
	.serdes_tbl_hbr  = qmp_v3_dp_serdes_tbl_hbr,
	.serdes_tbl_hbr_num = ARRAY_SIZE(qmp_v3_dp_serdes_tbl_hbr),
	.serdes_tbl_hbr2 = qmp_v3_dp_serdes_tbl_hbr2,
	.serdes_tbl_hbr2_num = ARRAY_SIZE(qmp_v3_dp_serdes_tbl_hbr2),
	.serdes_tbl_hbr3 = qmp_v3_dp_serdes_tbl_hbr3,
	.serdes_tbl_hbr3_num = ARRAY_SIZE(qmp_v3_dp_serdes_tbl_hbr3),

	.swing_hbr_rbr  = &qmp_dp_v3_voltage_swing_hbr_rbr,
	.pre_emphasis_hbr_rbr = &qmp_dp_v3_pre_emphasis_hbr_rbr,
	.swing_hbr3_hbr2 = &qmp_dp_v3_voltage_swing_hbr3_hbr2,
	.pre_emphasis_hbr3_hbr2 = &qmp_dp_v3_pre_emphasis_hbr3_hbr2,

	.dp_aux_init  = qmp_v3_dp_aux_init,
	.configure_dp_tx = qmp_v3_configure_dp_tx,
	.configure_dp_phy = qmp_v3_configure_dp_phy,
	.calibrate_dp_phy = qmp_v3_calibrate_dp_phy,

	.reset_list  = msm8996_usb3phy_reset_l,
	.num_resets  = ARRAY_SIZE(msm8996_usb3phy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v3_usb3phy_regs_layout,
};

static const struct qmp_phy_cfg sm8250_usb3dpphy_cfg = {
	.offsets  = &qmp_combo_offsets_v3,

	.serdes_tbl  = sm8150_usb3_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(sm8150_usb3_serdes_tbl),
	.tx_tbl   = sm8250_usb3_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(sm8250_usb3_tx_tbl),
	.rx_tbl   = sm8250_usb3_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(sm8250_usb3_rx_tbl),
	.pcs_tbl  = sm8250_usb3_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(sm8250_usb3_pcs_tbl),
	.pcs_usb_tbl  = sm8250_usb3_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(sm8250_usb3_pcs_usb_tbl),

	.dp_serdes_tbl  = qmp_v4_dp_serdes_tbl,
	.dp_serdes_tbl_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl),
	.dp_tx_tbl  = qmp_v4_dp_tx_tbl,
	.dp_tx_tbl_num  = ARRAY_SIZE(qmp_v4_dp_tx_tbl),

	.serdes_tbl_rbr  = qmp_v4_dp_serdes_tbl_rbr,
	.serdes_tbl_rbr_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl_rbr),
	.serdes_tbl_hbr  = qmp_v4_dp_serdes_tbl_hbr,
	.serdes_tbl_hbr_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl_hbr),
	.serdes_tbl_hbr2 = qmp_v4_dp_serdes_tbl_hbr2,
	.serdes_tbl_hbr2_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl_hbr2),
	.serdes_tbl_hbr3 = qmp_v4_dp_serdes_tbl_hbr3,
	.serdes_tbl_hbr3_num = ARRAY_SIZE(qmp_v4_dp_serdes_tbl_hbr3),

	.swing_hbr_rbr  = &qmp_dp_v3_voltage_swing_hbr_rbr,
	.pre_emphasis_hbr_rbr = &qmp_dp_v3_pre_emphasis_hbr_rbr,
	.swing_hbr3_hbr2 = &qmp_dp_v3_voltage_swing_hbr3_hbr2,
	.pre_emphasis_hbr3_hbr2 = &qmp_dp_v3_pre_emphasis_hbr3_hbr2,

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
	.pcs_usb_offset  = 0x300,

	.has_pwrdn_delay = true,
};

#endif
