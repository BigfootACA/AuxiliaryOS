/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QMP_PCIE_DATA_X1E80100_GLYMUR_CONFIGS_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QMP_PCIE_DATA_X1E80100_GLYMUR_CONFIGS_H

#include"sdx55-sa8775p-configs.h"

static const struct qmp_phy_cfg x1e80100_qmp_gen4x4_pciephy_cfg = {
	.lanes = 4,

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

	.serdes_4ln_tbl  = x1e80100_qmp_gen4x4_pcie_serdes_4ln_tbl,
	.serdes_4ln_num  = ARRAY_SIZE(x1e80100_qmp_gen4x4_pcie_serdes_4ln_tbl),

	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v6_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS_4_20,
};

static const struct qmp_phy_cfg x1e80100_qmp_gen4x8_pciephy_cfg = {
	.lanes = 8,

	.offsets  = &qmp_pcie_offsets_v6_30,
	.tbls = {
		.serdes   = x1e80100_qmp_gen4x8_pcie_serdes_tbl,
		.serdes_num  = ARRAY_SIZE(x1e80100_qmp_gen4x8_pcie_serdes_tbl),
		.rx   = x1e80100_qmp_gen4x8_pcie_rx_tbl,
		.rx_num   = ARRAY_SIZE(x1e80100_qmp_gen4x8_pcie_rx_tbl),
		.txz   = x1e80100_qmp_gen4x8_pcie_txz_tbl,
		.txz_num  = ARRAY_SIZE(x1e80100_qmp_gen4x8_pcie_txz_tbl),
		.rxz   = x1e80100_qmp_gen4x8_pcie_rxz_tbl,
		.rxz_num  = ARRAY_SIZE(x1e80100_qmp_gen4x8_pcie_rxz_tbl),
		.pcs   = x1e80100_qmp_gen4x8_pcie_pcs_tbl,
		.pcs_num  = ARRAY_SIZE(x1e80100_qmp_gen4x8_pcie_pcs_tbl),
		.pcs_misc  = x1e80100_qmp_gen4x8_pcie_pcs_misc_tbl,
		.pcs_misc_num  = ARRAY_SIZE(x1e80100_qmp_gen4x8_pcie_pcs_misc_tbl),
		.ln_shrd  = x1e80100_qmp_gen4x8_pcie_ln_shrd_tbl,
		.ln_shrd_num  = ARRAY_SIZE(x1e80100_qmp_gen4x8_pcie_ln_shrd_tbl),
	},

	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v6_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS_4_20,
};

static const struct qmp_phy_cfg qmp_v6_gen4x4_pciephy_cfg = {
	.lanes = 4,

	.offsets                = &qmp_pcie_offsets_v6_20,

	.reset_list             = sdm845_pciephy_reset_l,
	.num_resets             = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list              = qmp_phy_vreg_l,
	.num_vregs              = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs                   = pciephy_v6_regs_layout,

	.pwrdn_ctrl             = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status             = PHYSTATUS_4_20,
};

static const struct qmp_phy_cfg qmp_v8_gen3x2_pciephy_cfg = {
	.lanes = 2,

	.offsets  = &qmp_pcie_offsets_v8_0,

	.tbls = {
		.serdes   = kaanapali_qmp_gen3x2_pcie_serdes_tbl,
		.serdes_num  = ARRAY_SIZE(kaanapali_qmp_gen3x2_pcie_serdes_tbl),
		.tx   = kaanapali_qmp_gen3x2_pcie_tx_tbl,
		.tx_num   = ARRAY_SIZE(kaanapali_qmp_gen3x2_pcie_tx_tbl),
		.rx   = kaanapali_qmp_gen3x2_pcie_rx_tbl,
		.rx_num   = ARRAY_SIZE(kaanapali_qmp_gen3x2_pcie_rx_tbl),
		.pcs   = kaanapali_qmp_gen3x2_pcie_pcs_tbl,
		.pcs_num  = ARRAY_SIZE(kaanapali_qmp_gen3x2_pcie_pcs_tbl),
		.pcs_misc  = kaanapali_qmp_gen3x2_pcie_pcs_misc_tbl,
		.pcs_misc_num  = ARRAY_SIZE(kaanapali_qmp_gen3x2_pcie_pcs_misc_tbl),
	},

	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = pciephy_v8_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS_4_20,
};

static const struct qmp_phy_cfg glymur_qmp_gen5x4_pciephy_cfg = {
	.lanes = 4,

	.offsets  = &qmp_pcie_offsets_v8_50,

	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),

	.regs   = pciephy_v8_50_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS_4_20,
};

static const struct qmp_phy_cfg glymur_qmp_gen4x2_pciephy_cfg = {
	.lanes = 2,

	.offsets  = &qmp_pcie_offsets_v8_0,

	.reset_list  = sdm845_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(sdm845_pciephy_reset_l),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),

	.regs   = pciephy_v8_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS_4_20,
};

#endif
