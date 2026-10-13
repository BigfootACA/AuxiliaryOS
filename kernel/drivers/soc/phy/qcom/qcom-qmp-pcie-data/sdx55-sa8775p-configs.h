/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QMP_PCIE_DATA_SDX55_SA8775P_CONFIGS_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QMP_PCIE_DATA_SDX55_SA8775P_CONFIGS_H

#include"ipq9574-sc8280xp-configs.h"

static const struct qmp_phy_cfg sdx55_qmp_pciephy_cfg = {
	.lanes   = 2,

	.offsets  = &qmp_pcie_offsets_v4_20,

	.tbls = {
		.serdes  = sdx55_qmp_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sdx55_qmp_pcie_serdes_tbl),
		.tx  = sdx55_qmp_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sdx55_qmp_pcie_tx_tbl),
		.rx  = sdx55_qmp_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(sdx55_qmp_pcie_rx_tbl),
		.pcs  = sdx55_qmp_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sdx55_qmp_pcie_pcs_tbl),
		.pcs_misc = sdx55_qmp_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sdx55_qmp_pcie_pcs_misc_tbl),
	},

	.tbls_rc = &(const struct qmp_phy_cfg_tbls) {
		.serdes  = sdx55_qmp_pcie_rc_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sdx55_qmp_pcie_rc_serdes_tbl),
		.pcs_misc = sdx55_qmp_pcie_rc_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sdx55_qmp_pcie_rc_pcs_misc_tbl),
	},

	.tbls_ep = &(const struct qmp_phy_cfg_tbls) {
		.serdes  = sdx55_qmp_pcie_ep_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sdx55_qmp_pcie_ep_serdes_tbl),
		.pcs_lane1 = sdx55_qmp_pcie_ep_pcs_lane1_tbl,
		.pcs_lane1_num = ARRAY_SIZE(sdx55_qmp_pcie_ep_pcs_lane1_tbl),
	},

	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v4_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS_4_20,
};

static const struct qmp_phy_cfg sm8350_qmp_gen3x1_pciephy_cfg = {
	.lanes   = 1,

	.offsets  = &qmp_pcie_offsets_v5,

	.tbls = {
		.serdes  = sm8450_qmp_gen3_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sm8450_qmp_gen3_pcie_serdes_tbl),
		.tx  = sm8350_qmp_gen3x1_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sm8350_qmp_gen3x1_pcie_tx_tbl),
		.rx  = sm8450_qmp_gen3_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(sm8450_qmp_gen3_pcie_rx_tbl),
		.pcs  = sm8450_qmp_gen3_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sm8450_qmp_gen3_pcie_pcs_tbl),
		.pcs_misc = sm8450_qmp_gen3x1_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sm8450_qmp_gen3x1_pcie_pcs_misc_tbl),
	},

	.tbls_rc = &(const struct qmp_phy_cfg_tbls) {
		.serdes  = sm8450_qmp_gen3x1_pcie_rc_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sm8450_qmp_gen3x1_pcie_rc_serdes_tbl),
		.rx  = sm8350_qmp_gen3x1_pcie_rc_rx_tbl,
		.rx_num  = ARRAY_SIZE(sm8350_qmp_gen3x1_pcie_rc_rx_tbl),
	},

	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v5_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
};

static const struct qmp_phy_cfg sm8350_qmp_gen3x2_pciephy_cfg = {
	.lanes   = 2,

	.offsets  = &qmp_pcie_offsets_v5,

	.tbls = {
		.serdes  = sm8450_qmp_gen3_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sm8450_qmp_gen3_pcie_serdes_tbl),
		.tx  = sm8350_qmp_gen3x2_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sm8350_qmp_gen3x2_pcie_tx_tbl),
		.rx  = sm8450_qmp_gen3_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(sm8450_qmp_gen3_pcie_rx_tbl),
		.pcs  = sm8450_qmp_gen3_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sm8450_qmp_gen3_pcie_pcs_tbl),
		.pcs_misc = sc8280xp_qmp_gen3x2_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sc8280xp_qmp_gen3x2_pcie_pcs_misc_tbl),
	},

	.tbls_rc = &(const struct qmp_phy_cfg_tbls) {
		.rx  = sm8350_qmp_gen3x2_pcie_rc_rx_tbl,
		.rx_num  = ARRAY_SIZE(sm8350_qmp_gen3x2_pcie_rc_rx_tbl),
		.pcs  = sm8350_qmp_gen3x2_pcie_rc_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sm8350_qmp_gen3x2_pcie_rc_pcs_tbl),
	},

	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v5_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
};

static const struct qmp_phy_cfg sdx65_qmp_pciephy_cfg = {
	.lanes                  = 2,

	.offsets  = &qmp_pcie_offsets_v6_20,

	.tbls = {
			.serdes         = sdx65_qmp_pcie_serdes_tbl,
			.serdes_num     = ARRAY_SIZE(sdx65_qmp_pcie_serdes_tbl),
			.tx             = sdx65_qmp_pcie_tx_tbl,
			.tx_num         = ARRAY_SIZE(sdx65_qmp_pcie_tx_tbl),
			.rx             = sdx65_qmp_pcie_rx_tbl,
			.rx_num         = ARRAY_SIZE(sdx65_qmp_pcie_rx_tbl),
			.pcs            = sdx65_qmp_pcie_pcs_tbl,
			.pcs_num        = ARRAY_SIZE(sdx65_qmp_pcie_pcs_tbl),
			.pcs_misc       = sdx65_qmp_pcie_pcs_misc_tbl,
			.pcs_misc_num   = ARRAY_SIZE(sdx65_qmp_pcie_pcs_misc_tbl),
			.pcs_lane1       = sdx65_qmp_pcie_pcs_lane1_tbl,
			.pcs_lane1_num   = ARRAY_SIZE(sdx65_qmp_pcie_pcs_lane1_tbl),
		},
	.reset_list             = sdm845_pciephy_reset_l,
	.num_resets             = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list              = qmp_phy_vreg_l,
	.num_vregs              = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs                   = pciephy_v6_regs_layout,

	.pwrdn_ctrl             = SW_PWRDN,
	.phy_status             = PHYSTATUS_4_20,
};

static const struct qmp_phy_cfg sm8450_qmp_gen3x1_pciephy_cfg = {
	.lanes   = 1,

	.offsets  = &qmp_pcie_offsets_v5,

	.tbls = {
		.serdes  = sm8450_qmp_gen3_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sm8450_qmp_gen3_pcie_serdes_tbl),
		.tx  = sm8450_qmp_gen3x1_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sm8450_qmp_gen3x1_pcie_tx_tbl),
		.rx  = sm8450_qmp_gen3_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(sm8450_qmp_gen3_pcie_rx_tbl),
		.pcs  = sm8450_qmp_gen3_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sm8450_qmp_gen3_pcie_pcs_tbl),
		.pcs_misc = sm8450_qmp_gen3x1_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sm8450_qmp_gen3x1_pcie_pcs_misc_tbl),
	},

	.tbls_rc = &(const struct qmp_phy_cfg_tbls) {
		.serdes  = sm8450_qmp_gen3x1_pcie_rc_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sm8450_qmp_gen3x1_pcie_rc_serdes_tbl),
		.rx  = sm8450_qmp_gen3x1_pcie_rc_rx_tbl,
		.rx_num  = ARRAY_SIZE(sm8450_qmp_gen3x1_pcie_rc_rx_tbl),
	},

	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v5_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
};

static const struct qmp_phy_cfg sm8450_qmp_gen4x2_pciephy_cfg = {
	.lanes   = 2,

	.offsets  = &qmp_pcie_offsets_v5_20,

	.tbls = {
		.serdes  = sm8450_qmp_gen4x2_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sm8450_qmp_gen4x2_pcie_serdes_tbl),
		.tx  = sm8450_qmp_gen4x2_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sm8450_qmp_gen4x2_pcie_tx_tbl),
		.rx  = sm8450_qmp_gen4x2_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(sm8450_qmp_gen4x2_pcie_rx_tbl),
		.pcs  = sm8450_qmp_gen4x2_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sm8450_qmp_gen4x2_pcie_pcs_tbl),
		.pcs_misc = sm8450_qmp_gen4x2_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sm8450_qmp_gen4x2_pcie_pcs_misc_tbl),
	},

	.tbls_rc = &(const struct qmp_phy_cfg_tbls) {
		.serdes  = sm8450_qmp_gen4x2_pcie_rc_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sm8450_qmp_gen4x2_pcie_rc_serdes_tbl),
		.pcs_misc = sm8450_qmp_gen4x2_pcie_rc_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sm8450_qmp_gen4x2_pcie_rc_pcs_misc_tbl),
	},

	.tbls_ep = &(const struct qmp_phy_cfg_tbls) {
		.serdes  = sm8450_qmp_gen4x2_pcie_ep_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sm8450_qmp_gen4x2_pcie_ep_serdes_tbl),
		.pcs_misc = sm8450_qmp_gen4x2_pcie_ep_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sm8450_qmp_gen4x2_pcie_ep_pcs_misc_tbl),
	},

	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v5_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS_4_20,

	/* 20MHz PHY AUX Clock */
	.aux_clock_rate  = 20000000,
};

static const struct qmp_phy_cfg sm8550_qmp_gen3x2_pciephy_cfg = {
	.lanes = 2,

	.offsets  = &qmp_pcie_offsets_v5,

	.tbls = {
		.serdes  = sm8550_qmp_gen3x2_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sm8550_qmp_gen3x2_pcie_serdes_tbl),
		.tx  = sm8550_qmp_gen3x2_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sm8550_qmp_gen3x2_pcie_tx_tbl),
		.rx  = sm8550_qmp_gen3x2_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(sm8550_qmp_gen3x2_pcie_rx_tbl),
		.pcs  = sm8550_qmp_gen3x2_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sm8550_qmp_gen3x2_pcie_pcs_tbl),
		.pcs_misc = sm8550_qmp_gen3x2_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sm8550_qmp_gen3x2_pcie_pcs_misc_tbl),
	},
	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v5_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
};

static const struct qmp_phy_cfg sm8750_qmp_gen3x2_pciephy_cfg = {
	.lanes = 2,

	.offsets  = &qmp_pcie_offsets_v7,

	.tbls = {
		.serdes  = sm8750_qmp_gen3x2_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sm8750_qmp_gen3x2_pcie_serdes_tbl),
		.tx  = sm8750_qmp_gen3x2_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sm8750_qmp_gen3x2_pcie_tx_tbl),
		.rx  = sm8750_qmp_gen3x2_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(sm8750_qmp_gen3x2_pcie_rx_tbl),
		.pcs  = sm8750_qmp_gen3x2_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sm8750_qmp_gen3x2_pcie_pcs_tbl),
		.pcs_misc = sm8750_qmp_gen3x2_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sm8750_qmp_gen3x2_pcie_pcs_misc_tbl),
	},
	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v7_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
};

static const struct qmp_phy_cfg sm8550_qmp_gen4x2_pciephy_cfg = {
	.lanes = 2,

	.offsets  = &qmp_pcie_offsets_v6_20,

	.tbls = {
		.serdes   = sm8550_qmp_gen4x2_pcie_serdes_tbl,
		.serdes_num  = ARRAY_SIZE(sm8550_qmp_gen4x2_pcie_serdes_tbl),
		.tx   = sm8550_qmp_gen4x2_pcie_tx_tbl,
		.tx_num   = ARRAY_SIZE(sm8550_qmp_gen4x2_pcie_tx_tbl),
		.rx   = sm8550_qmp_gen4x2_pcie_rx_tbl,
		.rx_num   = ARRAY_SIZE(sm8550_qmp_gen4x2_pcie_rx_tbl),
		.pcs   = sm8550_qmp_gen4x2_pcie_pcs_tbl,
		.pcs_num  = ARRAY_SIZE(sm8550_qmp_gen4x2_pcie_pcs_tbl),
		.pcs_misc  = sm8550_qmp_gen4x2_pcie_pcs_misc_tbl,
		.pcs_misc_num  = ARRAY_SIZE(sm8550_qmp_gen4x2_pcie_pcs_misc_tbl),
		.ln_shrd  = sm8550_qmp_gen4x2_pcie_ln_shrd_tbl,
		.ln_shrd_num  = ARRAY_SIZE(sm8550_qmp_gen4x2_pcie_ln_shrd_tbl),
	},
	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = sm8550_qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(sm8550_qmp_phy_vreg_l),
	.regs   = pciephy_v6_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS_4_20,

	/* 20MHz PHY AUX Clock */
	.aux_clock_rate  = 20000000,
};

static const struct qmp_phy_cfg sm8650_qmp_gen4x2_pciephy_cfg = {
	.lanes = 2,

	.offsets  = &qmp_pcie_offsets_v6_20,

	.tbls = {
		.serdes   = sm8550_qmp_gen4x2_pcie_serdes_tbl,
		.serdes_num  = ARRAY_SIZE(sm8550_qmp_gen4x2_pcie_serdes_tbl),
		.tx   = sm8550_qmp_gen4x2_pcie_tx_tbl,
		.tx_num   = ARRAY_SIZE(sm8550_qmp_gen4x2_pcie_tx_tbl),
		.rx   = sm8650_qmp_gen4x2_pcie_rx_tbl,
		.rx_num   = ARRAY_SIZE(sm8650_qmp_gen4x2_pcie_rx_tbl),
		.pcs   = sm8550_qmp_gen4x2_pcie_pcs_tbl,
		.pcs_num  = ARRAY_SIZE(sm8550_qmp_gen4x2_pcie_pcs_tbl),
		.pcs_misc  = sm8550_qmp_gen4x2_pcie_pcs_misc_tbl,
		.pcs_misc_num  = ARRAY_SIZE(sm8550_qmp_gen4x2_pcie_pcs_misc_tbl),
		.ln_shrd  = sm8550_qmp_gen4x2_pcie_ln_shrd_tbl,
		.ln_shrd_num  = ARRAY_SIZE(sm8550_qmp_gen4x2_pcie_ln_shrd_tbl),
	},
	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = sm8550_qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(sm8550_qmp_phy_vreg_l),
	.regs   = pciephy_v6_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS_4_20,

	/* 20MHz PHY AUX Clock */
	.aux_clock_rate  = 20000000,
};

static const struct qmp_phy_cfg sa8775p_qmp_gen4x2_pciephy_cfg = {
	.lanes   = 2,
	.offsets  = &qmp_pcie_offsets_v5_20,

	.tbls = {
		.serdes  = sa8775p_qmp_gen4x2_pcie_serdes_alt_tbl,
		.serdes_num  = ARRAY_SIZE(sa8775p_qmp_gen4x2_pcie_serdes_alt_tbl),
		.tx  = sa8775p_qmp_gen4_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sa8775p_qmp_gen4_pcie_tx_tbl),
		.rx  = sa8775p_qmp_gen4x2_pcie_rx_alt_tbl,
		.rx_num  = ARRAY_SIZE(sa8775p_qmp_gen4x2_pcie_rx_alt_tbl),
		.pcs  = sa8775p_qmp_gen4_pcie_pcs_alt_tbl,
		.pcs_num = ARRAY_SIZE(sa8775p_qmp_gen4_pcie_pcs_alt_tbl),
		.pcs_misc = sa8775p_qmp_gen4_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sa8775p_qmp_gen4_pcie_pcs_misc_tbl),
		.pcs_lane1 = sdx65_qmp_pcie_pcs_lane1_tbl,
		.pcs_lane1_num = ARRAY_SIZE(sdx65_qmp_pcie_pcs_lane1_tbl),
		.ln_shrd  = sa8775p_qmp_gen4x2_pcie_ln_shrd_tbl,
		.ln_shrd_num  = ARRAY_SIZE(sa8775p_qmp_gen4x2_pcie_ln_shrd_tbl),

	},

	.tbls_rc = &(const struct qmp_phy_cfg_tbls) {
		.serdes  = sa8775p_qmp_gen4x2_pcie_rc_serdes_alt_tbl,
		.serdes_num = ARRAY_SIZE(sa8775p_qmp_gen4x2_pcie_rc_serdes_alt_tbl),
		.pcs_misc = sa8775p_qmp_gen4_pcie_rc_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sa8775p_qmp_gen4_pcie_rc_pcs_misc_tbl),
	},

	.tbls_ep = &(const struct qmp_phy_cfg_tbls) {
		.serdes  = sa8775p_qmp_gen4x2_pcie_ep_serdes_alt_tbl,
		.serdes_num = ARRAY_SIZE(sa8775p_qmp_gen4x2_pcie_ep_serdes_alt_tbl),
		.pcs_misc = sm8450_qmp_gen4x2_pcie_ep_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sm8450_qmp_gen4x2_pcie_ep_pcs_misc_tbl),
		.pcs  = sa8775p_qmp_gen4x2_pcie_ep_pcs_alt_tbl,
		.pcs_num = ARRAY_SIZE(sa8775p_qmp_gen4x2_pcie_ep_pcs_alt_tbl),
	},

	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v5_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS_4_20,
};

static const struct qmp_phy_cfg sa8775p_qmp_gen4x4_pciephy_cfg = {
	.lanes = 4,
	.offsets  = &qmp_pcie_offsets_v5_30,

	.tbls = {
		.serdes  = sa8775p_qmp_gen4x4_pcie_serdes_alt_tbl,
		.serdes_num  = ARRAY_SIZE(sa8775p_qmp_gen4x4_pcie_serdes_alt_tbl),
		.tx  = sa8775p_qmp_gen4_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sa8775p_qmp_gen4_pcie_tx_tbl),
		.rx   = sa8775p_qmp_gen4x4_pcie_rx_alt_tbl,
		.rx_num  = ARRAY_SIZE(sa8775p_qmp_gen4x4_pcie_rx_alt_tbl),
		.pcs  = sa8775p_qmp_gen4_pcie_pcs_alt_tbl,
		.pcs_num = ARRAY_SIZE(sa8775p_qmp_gen4_pcie_pcs_alt_tbl),
		.pcs_misc  = sa8775p_qmp_gen4_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sa8775p_qmp_gen4_pcie_pcs_misc_tbl),
	},

	.tbls_rc = &(const struct qmp_phy_cfg_tbls) {
		.serdes  = sa8775p_qmp_gen4x4_pcie_rc_serdes_alt_tbl,
		.serdes_num = ARRAY_SIZE(sa8775p_qmp_gen4x4_pcie_rc_serdes_alt_tbl),
		.pcs_misc = sa8775p_qmp_gen4_pcie_rc_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sa8775p_qmp_gen4_pcie_rc_pcs_misc_tbl),
	},

	.tbls_ep = &(const struct qmp_phy_cfg_tbls) {
		.serdes  = sa8775p_qmp_gen4x2_pcie_ep_serdes_alt_tbl,
		.serdes_num = ARRAY_SIZE(sa8775p_qmp_gen4x2_pcie_ep_serdes_alt_tbl),
		.pcs_misc = sm8450_qmp_gen4x2_pcie_ep_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sm8450_qmp_gen4x2_pcie_ep_pcs_misc_tbl),
	},

	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v5_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS_4_20,
};

static const struct qmp_phy_cfg x1e80100_qmp_gen4x2_pciephy_cfg = {
	.lanes = 2,

	.offsets  = &qmp_pcie_offsets_v6_20,

	.tbls = {
		.serdes   = x1e80100_qmp_gen4x2_pcie_serdes_tbl,
		.serdes_num  = ARRAY_SIZE(x1e80100_qmp_gen4x2_pcie_serdes_tbl),
		.tx   = x1e80100_qmp_gen4x2_pcie_tx_tbl,
		.tx_num   = ARRAY_SIZE(x1e80100_qmp_gen4x2_pcie_tx_tbl),
		.rx   = x1e80100_qmp_gen4x2_pcie_rx_tbl,
		.rx_num   = ARRAY_SIZE(x1e80100_qmp_gen4x2_pcie_rx_tbl),
		.pcs   = x1e80100_qmp_gen4x2_pcie_pcs_tbl,
		.pcs_num  = ARRAY_SIZE(x1e80100_qmp_gen4x2_pcie_pcs_tbl),
		.pcs_misc  = x1e80100_qmp_gen4x2_pcie_pcs_misc_tbl,
		.pcs_misc_num  = ARRAY_SIZE(x1e80100_qmp_gen4x2_pcie_pcs_misc_tbl),
		.ln_shrd  = x1e80100_qmp_gen4x2_pcie_ln_shrd_tbl,
		.ln_shrd_num  = ARRAY_SIZE(x1e80100_qmp_gen4x2_pcie_ln_shrd_tbl),
	},

	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v6_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS_4_20,
};

#endif
