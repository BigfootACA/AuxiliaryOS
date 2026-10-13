/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QMP_PCIE_DATA_IPQ9574_SC8280XP_CONFIGS_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QMP_PCIE_DATA_IPQ9574_SC8280XP_CONFIGS_H

#include"kaanapali-ipq8074-configs.h"

static const struct qmp_phy_cfg ipq9574_gen3x2_pciephy_cfg = {
	.lanes   = 2,

	.offsets  = &qmp_pcie_offsets_ipq9574,

	.tbls = {
		.serdes  = ipq9574_gen3x2_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(ipq9574_gen3x2_pcie_serdes_tbl),
		.tx  = ipq8074_pcie_gen3_tx_tbl,
		.tx_num  = ARRAY_SIZE(ipq8074_pcie_gen3_tx_tbl),
		.rx  = ipq9574_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(ipq9574_pcie_rx_tbl),
		.pcs  = ipq9574_gen3x2_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(ipq9574_gen3x2_pcie_pcs_tbl),
		.pcs_misc = ipq9574_gen3x2_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(ipq9574_gen3x2_pcie_pcs_misc_tbl),
	},
	.reset_list  = ipq8074_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(ipq8074_pciephy_reset_l),
	.vreg_list  = NULL,
	.num_vregs  = 0,
	.regs   = pciephy_v5_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
	.pipe_clock_rate = 250000000,
};

static const struct qmp_phy_cfg qcs615_pciephy_cfg = {
	.lanes   = 1,

	.offsets  = &qmp_pcie_offsets_v2,

	.tbls = {
		.serdes  = qcs615_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(qcs615_pcie_serdes_tbl),
		.tx  = qcs615_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(qcs615_pcie_tx_tbl),
		.rx  = qcs615_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(qcs615_pcie_rx_tbl),
		.pcs  = qcs615_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(qcs615_pcie_pcs_tbl),
	},
	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v2_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
};

static const struct qmp_phy_cfg qcs8300_qmp_gen4x2_pciephy_cfg = {
	.lanes   = 2,
	.offsets  = &qmp_pcie_offsets_v5_20,

	.tbls = {
		.serdes  = sa8775p_qmp_gen4x2_pcie_serdes_alt_tbl,
		.serdes_num  = ARRAY_SIZE(sa8775p_qmp_gen4x2_pcie_serdes_alt_tbl),
		.tx  = sa8775p_qmp_gen4_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sa8775p_qmp_gen4_pcie_tx_tbl),
		.rx  = qcs8300_qmp_gen4x2_pcie_rx_alt_tbl,
		.rx_num  = ARRAY_SIZE(qcs8300_qmp_gen4x2_pcie_rx_alt_tbl),
		.pcs  = sa8775p_qmp_gen4_pcie_pcs_alt_tbl,
		.pcs_num = ARRAY_SIZE(sa8775p_qmp_gen4_pcie_pcs_alt_tbl),
		.pcs_misc  = sa8775p_qmp_gen4_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sa8775p_qmp_gen4_pcie_pcs_misc_tbl),
	},

	.tbls_rc = &(const struct qmp_phy_cfg_tbls) {
		.serdes  = sa8775p_qmp_gen4x2_pcie_rc_serdes_alt_tbl,
		.serdes_num = ARRAY_SIZE(sa8775p_qmp_gen4x2_pcie_rc_serdes_alt_tbl),
		.pcs_misc = sa8775p_qmp_gen4_pcie_rc_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sa8775p_qmp_gen4_pcie_rc_pcs_misc_tbl),
	},

	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v5_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS_4_20,
};

static const struct qmp_phy_cfg sdm845_qmp_pciephy_cfg = {
	.lanes   = 1,

	.offsets  = &qmp_pcie_offsets_v3,

	.tbls = {
		.serdes  = sdm845_qmp_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sdm845_qmp_pcie_serdes_tbl),
		.tx  = sdm845_qmp_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sdm845_qmp_pcie_tx_tbl),
		.rx  = sdm845_qmp_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(sdm845_qmp_pcie_rx_tbl),
		.pcs  = sdm845_qmp_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sdm845_qmp_pcie_pcs_tbl),
		.pcs_misc = sdm845_qmp_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sdm845_qmp_pcie_pcs_misc_tbl),
	},
	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v3_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
};

static const struct qmp_phy_cfg sdm845_qhp_pciephy_cfg = {
	.lanes   = 1,

	.offsets  = &qmp_pcie_offsets_qhp,

	.tbls = {
		.serdes  = sdm845_qhp_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sdm845_qhp_pcie_serdes_tbl),
		.tx  = sdm845_qhp_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sdm845_qhp_pcie_tx_tbl),
		.pcs  = sdm845_qhp_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sdm845_qhp_pcie_pcs_tbl),
	},
	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = sdm845_qhp_pciephy_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
};

static const struct qmp_phy_cfg sm8250_qmp_gen3x1_pciephy_cfg = {
	.lanes   = 1,

	.offsets  = &qmp_pcie_offsets_v4x1,

	.tbls = {
		.serdes  = sm8250_qmp_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sm8250_qmp_pcie_serdes_tbl),
		.tx  = sm8250_qmp_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sm8250_qmp_pcie_tx_tbl),
		.rx  = sm8250_qmp_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(sm8250_qmp_pcie_rx_tbl),
		.pcs  = sm8250_qmp_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sm8250_qmp_pcie_pcs_tbl),
		.pcs_misc = sm8250_qmp_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sm8250_qmp_pcie_pcs_misc_tbl),
	},
	.tbls_rc = &(const struct qmp_phy_cfg_tbls) {
		.serdes  = sm8250_qmp_gen3x1_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sm8250_qmp_gen3x1_pcie_serdes_tbl),
		.rx  = sm8250_qmp_gen3x1_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(sm8250_qmp_gen3x1_pcie_rx_tbl),
		.pcs  = sm8250_qmp_gen3x1_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sm8250_qmp_gen3x1_pcie_pcs_tbl),
		.pcs_misc = sm8250_qmp_gen3x1_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sm8250_qmp_gen3x1_pcie_pcs_misc_tbl),
	},
	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v4_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
};

static const struct qmp_phy_cfg sm8250_qmp_gen3x2_pciephy_cfg = {
	.lanes   = 2,

	.offsets  = &qmp_pcie_offsets_v4x2,

	.tbls = {
		.serdes  = sm8250_qmp_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sm8250_qmp_pcie_serdes_tbl),
		.tx  = sm8250_qmp_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sm8250_qmp_pcie_tx_tbl),
		.rx  = sm8250_qmp_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(sm8250_qmp_pcie_rx_tbl),
		.pcs  = sm8250_qmp_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sm8250_qmp_pcie_pcs_tbl),
		.pcs_misc = sm8250_qmp_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sm8250_qmp_pcie_pcs_misc_tbl),
	},
	.tbls_rc = &(const struct qmp_phy_cfg_tbls) {
		.tx  = sm8250_qmp_gen3x2_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sm8250_qmp_gen3x2_pcie_tx_tbl),
		.rx  = sm8250_qmp_gen3x2_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(sm8250_qmp_gen3x2_pcie_rx_tbl),
		.pcs  = sm8250_qmp_gen3x2_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sm8250_qmp_gen3x2_pcie_pcs_tbl),
		.pcs_misc = sm8250_qmp_gen3x2_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sm8250_qmp_gen3x2_pcie_pcs_misc_tbl),
	},
	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v4_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
};

static const struct qmp_phy_cfg msm8998_pciephy_cfg = {
	.lanes   = 1,

	.offsets  = &qmp_pcie_offsets_v3,

	.tbls = {
		.serdes  = msm8998_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(msm8998_pcie_serdes_tbl),
		.tx  = msm8998_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(msm8998_pcie_tx_tbl),
		.rx  = msm8998_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(msm8998_pcie_rx_tbl),
		.pcs  = msm8998_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(msm8998_pcie_pcs_tbl),
	},
	.reset_list  = ipq8074_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(ipq8074_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v3_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,

	.skip_start_delay = true,
};

static const struct qmp_phy_cfg sar2130p_qmp_gen3x2_pciephy_cfg = {
	.lanes = 2,

	.offsets  = &qmp_pcie_offsets_v5,

	.tbls = {
		.tx  = sm8550_qmp_gen3x2_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sm8550_qmp_gen3x2_pcie_tx_tbl),
		.rx  = sm8550_qmp_gen3x2_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(sm8550_qmp_gen3x2_pcie_rx_tbl),
		.pcs  = sm8550_qmp_gen3x2_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sm8550_qmp_gen3x2_pcie_pcs_tbl),
		.pcs_lane1 = sar2130p_qmp_gen3x2_pcie_pcs_lane1_tbl,
		.pcs_lane1_num = ARRAY_SIZE(sar2130p_qmp_gen3x2_pcie_pcs_lane1_tbl),
	},
	.tbls_rc = &(const struct qmp_phy_cfg_tbls) {
		.serdes  = sar2130p_qmp_gen3x2_pcie_rc_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sar2130p_qmp_gen3x2_pcie_rc_serdes_tbl),
		.tx  = sar2130p_qmp_gen3x2_pcie_rc_tx_tbl,
		.tx_num  = ARRAY_SIZE(sar2130p_qmp_gen3x2_pcie_rc_tx_tbl),
		.pcs  = sar2130p_qmp_gen3x2_pcie_rc_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sar2130p_qmp_gen3x2_pcie_rc_pcs_tbl),
		.pcs_misc = sm8550_qmp_gen3x2_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sm8550_qmp_gen3x2_pcie_pcs_misc_tbl),
	},
	.tbls_ep = &(const struct qmp_phy_cfg_tbls) {
		.serdes  = sar2130p_qmp_gen3x2_pcie_ep_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sar2130p_qmp_gen3x2_pcie_ep_serdes_tbl),
		.pcs  = sar2130p_qmp_gen3x2_pcie_ep_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sar2130p_qmp_gen3x2_pcie_ep_pcs_tbl),
		.pcs_misc = sar2130p_qmp_gen3x2_pcie_ep_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sar2130p_qmp_gen3x2_pcie_ep_pcs_misc_tbl),
	},
	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v5_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
};

static const struct qmp_phy_cfg sc8180x_pciephy_cfg = {
	.lanes   = 2,

	.offsets  = &qmp_pcie_offsets_v4x2,

	.tbls = {
		.serdes  = sc8180x_qmp_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sc8180x_qmp_pcie_serdes_tbl),
		.tx  = sc8180x_qmp_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sc8180x_qmp_pcie_tx_tbl),
		.rx  = sc8180x_qmp_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(sc8180x_qmp_pcie_rx_tbl),
		.pcs  = sc8180x_qmp_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sc8180x_qmp_pcie_pcs_tbl),
		.pcs_misc = sc8180x_qmp_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sc8180x_qmp_pcie_pcs_misc_tbl),
	},
	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v4_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
};

static const struct qmp_phy_cfg sc8280xp_qmp_gen3x1_pciephy_cfg = {
	.lanes   = 1,

	.offsets  = &qmp_pcie_offsets_v5,

	.tbls = {
		.serdes  = sc8280xp_qmp_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sc8280xp_qmp_pcie_serdes_tbl),
		.tx  = sc8280xp_qmp_gen3x1_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sc8280xp_qmp_gen3x1_pcie_tx_tbl),
		.rx  = sc8280xp_qmp_gen3x1_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(sc8280xp_qmp_gen3x1_pcie_rx_tbl),
		.pcs  = sc8280xp_qmp_gen3x1_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sc8280xp_qmp_gen3x1_pcie_pcs_tbl),
		.pcs_misc = sc8280xp_qmp_gen3x1_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sc8280xp_qmp_gen3x1_pcie_pcs_misc_tbl),
	},

	.tbls_rc = &(const struct qmp_phy_cfg_tbls) {
		.serdes  = sc8280xp_qmp_gen3x1_pcie_rc_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sc8280xp_qmp_gen3x1_pcie_rc_serdes_tbl),
	},

	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v5_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
};

static const struct qmp_phy_cfg sc8280xp_qmp_gen3x2_pciephy_cfg = {
	.lanes   = 2,

	.offsets  = &qmp_pcie_offsets_v5,

	.tbls = {
		.serdes  = sc8280xp_qmp_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sc8280xp_qmp_pcie_serdes_tbl),
		.tx  = sc8280xp_qmp_gen3x2_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sc8280xp_qmp_gen3x2_pcie_tx_tbl),
		.rx  = sc8280xp_qmp_gen3x2_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(sc8280xp_qmp_gen3x2_pcie_rx_tbl),
		.pcs  = sc8280xp_qmp_gen3x2_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sc8280xp_qmp_gen3x2_pcie_pcs_tbl),
		.pcs_misc = sc8280xp_qmp_gen3x2_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sc8280xp_qmp_gen3x2_pcie_pcs_misc_tbl),
	},

	.tbls_rc = &(const struct qmp_phy_cfg_tbls) {
		.serdes  = sc8280xp_qmp_gen3x2_pcie_rc_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sc8280xp_qmp_gen3x2_pcie_rc_serdes_tbl),
	},

	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v5_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
};

static const struct qmp_phy_cfg sc8280xp_qmp_gen3x4_pciephy_cfg = {
	.lanes   = 4,

	.offsets  = &qmp_pcie_offsets_v5,

	.tbls = {
		.serdes  = sc8280xp_qmp_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sc8280xp_qmp_pcie_serdes_tbl),
		.tx  = sc8280xp_qmp_gen3x2_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(sc8280xp_qmp_gen3x2_pcie_tx_tbl),
		.rx  = sc8280xp_qmp_gen3x2_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(sc8280xp_qmp_gen3x2_pcie_rx_tbl),
		.pcs  = sc8280xp_qmp_gen3x2_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(sc8280xp_qmp_gen3x2_pcie_pcs_tbl),
		.pcs_misc = sc8280xp_qmp_gen3x2_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(sc8280xp_qmp_gen3x2_pcie_pcs_misc_tbl),
	},

	.tbls_rc = &(const struct qmp_phy_cfg_tbls) {
		.serdes  = sc8280xp_qmp_gen3x2_pcie_rc_serdes_tbl,
		.serdes_num = ARRAY_SIZE(sc8280xp_qmp_gen3x2_pcie_rc_serdes_tbl),
	},

	.serdes_4ln_tbl  = sc8280xp_qmp_gen3x4_pcie_serdes_4ln_tbl,
	.serdes_4ln_num  = ARRAY_SIZE(sc8280xp_qmp_gen3x4_pcie_serdes_4ln_tbl),

	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v5_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
};

#endif
