/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QMP_UFS_DATA_SC8280XP_SM8750_CONFIGS_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QMP_UFS_DATA_SC8280XP_SM8750_CONFIGS_H

#include"sm8550-sm8750-data.h"

static const struct qmp_phy_cfg sc8280xp_ufsphy_cfg = {
	.lanes   = 2,

	.offsets  = &qmp_ufs_offsets,
	.max_supported_gear = UFS_HS_G4,

	.tbls = {
		.serdes  = sm8350_ufsphy_serdes,
		.serdes_num = ARRAY_SIZE(sm8350_ufsphy_serdes),
		.tx  = sm8350_ufsphy_tx,
		.tx_num  = ARRAY_SIZE(sm8350_ufsphy_tx),
		.rx  = sm8350_ufsphy_rx,
		.rx_num  = ARRAY_SIZE(sm8350_ufsphy_rx),
		.pcs  = sm8350_ufsphy_pcs,
		.pcs_num = ARRAY_SIZE(sm8350_ufsphy_pcs),
	},
	.tbls_hs_b = {
		.serdes  = sm8350_ufsphy_hs_b_serdes,
		.serdes_num = ARRAY_SIZE(sm8350_ufsphy_hs_b_serdes),
	},
	.tbls_hs_overlay[0] = {
		.tx  = sm8350_ufsphy_g4_tx,
		.tx_num  = ARRAY_SIZE(sm8350_ufsphy_g4_tx),
		.rx  = sm8350_ufsphy_g4_rx,
		.rx_num  = ARRAY_SIZE(sm8350_ufsphy_g4_rx),
		.pcs  = sm8350_ufsphy_g4_pcs,
		.pcs_num = ARRAY_SIZE(sm8350_ufsphy_g4_pcs),
		.max_gear = UFS_HS_G4,
	},
	.vreg_list  = sc8280xp_ufsphy_vreg_l,
	.num_vregs  = ARRAY_SIZE(sc8280xp_ufsphy_vreg_l),
	.regs   = ufsphy_v5_regs_layout,
};

static const struct qmp_phy_cfg sdm845_ufsphy_cfg = {
	.lanes   = 2,

	.offsets  = &qmp_ufs_offsets,
	.max_supported_gear = UFS_HS_G3,

	.tbls = {
		.serdes  = sdm845_ufsphy_serdes,
		.serdes_num = ARRAY_SIZE(sdm845_ufsphy_serdes),
		.tx  = sdm845_ufsphy_tx,
		.tx_num  = ARRAY_SIZE(sdm845_ufsphy_tx),
		.rx  = sdm845_ufsphy_rx,
		.rx_num  = ARRAY_SIZE(sdm845_ufsphy_rx),
		.pcs  = sdm845_ufsphy_pcs,
		.pcs_num = ARRAY_SIZE(sdm845_ufsphy_pcs),
	},
	.tbls_hs_b = {
		.serdes  = sdm845_ufsphy_hs_b_serdes,
		.serdes_num = ARRAY_SIZE(sdm845_ufsphy_hs_b_serdes),
	},
	.vreg_list  = sdm845_ufsphy_vreg_l,
	.num_vregs  = ARRAY_SIZE(sdm845_ufsphy_vreg_l),
	.regs   = ufsphy_v3_regs_layout,
	.rx_linecfg_disable = QPHY_V3_PCS_UFS_LINECFG_DISABLE,

	.no_pcs_sw_reset = true,
	.has_rx_linecfg = true,
};

static const struct qmp_phy_cfg sm6115_ufsphy_cfg = {
	.lanes   = 1,

	.offsets  = &qmp_ufs_offsets,
	.max_supported_gear = UFS_HS_G3,

	.tbls = {
		.serdes  = sm6115_ufsphy_serdes,
		.serdes_num = ARRAY_SIZE(sm6115_ufsphy_serdes),
		.tx  = sm6115_ufsphy_tx,
		.tx_num  = ARRAY_SIZE(sm6115_ufsphy_tx),
		.rx  = sm6115_ufsphy_rx,
		.rx_num  = ARRAY_SIZE(sm6115_ufsphy_rx),
		.pcs  = sm6115_ufsphy_pcs,
		.pcs_num = ARRAY_SIZE(sm6115_ufsphy_pcs),
	},
	.tbls_hs_b = {
		.serdes  = sm6115_ufsphy_hs_b_serdes,
		.serdes_num = ARRAY_SIZE(sm6115_ufsphy_hs_b_serdes),
	},
	.vreg_list  = sm6115_ufsphy_vreg_l,
	.num_vregs  = ARRAY_SIZE(sm6115_ufsphy_vreg_l),
	.regs   = ufsphy_v2_regs_layout,

	.no_pcs_sw_reset = true,
};

static const struct qmp_phy_cfg sm7150_ufsphy_cfg = {
	.lanes   = 1,

	.offsets  = &qmp_ufs_offsets,
	.max_supported_gear = UFS_HS_G3,

	.tbls = {
		.serdes  = sdm845_ufsphy_serdes,
		.serdes_num = ARRAY_SIZE(sdm845_ufsphy_serdes),
		.tx  = sdm845_ufsphy_tx,
		.tx_num  = ARRAY_SIZE(sdm845_ufsphy_tx),
		.rx  = sm7150_ufsphy_rx,
		.rx_num  = ARRAY_SIZE(sm7150_ufsphy_rx),
		.pcs  = sm7150_ufsphy_pcs,
		.pcs_num = ARRAY_SIZE(sm7150_ufsphy_pcs),
	},
	.tbls_hs_b = {
		.serdes  = sdm845_ufsphy_hs_b_serdes,
		.serdes_num = ARRAY_SIZE(sdm845_ufsphy_hs_b_serdes),
	},
	.vreg_list  = sm7150_ufsphy_vreg_l,
	.num_vregs  = ARRAY_SIZE(sm7150_ufsphy_vreg_l),
	.regs   = ufsphy_v3_regs_layout,

	.no_pcs_sw_reset = true,
};

static const struct qmp_phy_cfg sm8150_ufsphy_cfg = {
	.lanes   = 2,

	.offsets  = &qmp_ufs_offsets,
	.max_supported_gear = UFS_HS_G4,

	.tbls = {
		.serdes  = sm8150_ufsphy_serdes,
		.serdes_num = ARRAY_SIZE(sm8150_ufsphy_serdes),
		.tx  = sm8150_ufsphy_tx,
		.tx_num  = ARRAY_SIZE(sm8150_ufsphy_tx),
		.rx  = sm8150_ufsphy_rx,
		.rx_num  = ARRAY_SIZE(sm8150_ufsphy_rx),
		.pcs  = sm8150_ufsphy_pcs,
		.pcs_num = ARRAY_SIZE(sm8150_ufsphy_pcs),
	},
	.tbls_hs_b = {
		.serdes  = sm8150_ufsphy_hs_b_serdes,
		.serdes_num = ARRAY_SIZE(sm8150_ufsphy_hs_b_serdes),
	},
	.tbls_hs_overlay[0] = {
		.tx  = sm8150_ufsphy_hs_g4_tx,
		.tx_num  = ARRAY_SIZE(sm8150_ufsphy_hs_g4_tx),
		.rx  = sm8150_ufsphy_hs_g4_rx,
		.rx_num  = ARRAY_SIZE(sm8150_ufsphy_hs_g4_rx),
		.pcs  = sm8150_ufsphy_hs_g4_pcs,
		.pcs_num = ARRAY_SIZE(sm8150_ufsphy_hs_g4_pcs),
		.max_gear = UFS_HS_G4,
	},
	.vreg_list  = sm8150_ufsphy_vreg_l,
	.num_vregs  = ARRAY_SIZE(sm8150_ufsphy_vreg_l),
	.regs   = ufsphy_v4_regs_layout,
};

static const struct qmp_phy_cfg sm8250_ufsphy_cfg = {
	.lanes   = 2,

	.offsets  = &qmp_ufs_offsets,
	.max_supported_gear = UFS_HS_G4,

	.tbls = {
		.serdes  = sm8150_ufsphy_serdes,
		.serdes_num = ARRAY_SIZE(sm8150_ufsphy_serdes),
		.tx  = sm8150_ufsphy_tx,
		.tx_num  = ARRAY_SIZE(sm8150_ufsphy_tx),
		.rx  = sm8150_ufsphy_rx,
		.rx_num  = ARRAY_SIZE(sm8150_ufsphy_rx),
		.pcs  = sm8150_ufsphy_pcs,
		.pcs_num = ARRAY_SIZE(sm8150_ufsphy_pcs),
	},
	.tbls_hs_b = {
		.serdes  = sm8150_ufsphy_hs_b_serdes,
		.serdes_num = ARRAY_SIZE(sm8150_ufsphy_hs_b_serdes),
	},
	.tbls_hs_overlay[0] = {
		.tx  = sm8250_ufsphy_hs_g4_tx,
		.tx_num  = ARRAY_SIZE(sm8250_ufsphy_hs_g4_tx),
		.rx  = sm8250_ufsphy_hs_g4_rx,
		.rx_num  = ARRAY_SIZE(sm8250_ufsphy_hs_g4_rx),
		.pcs  = sm8150_ufsphy_hs_g4_pcs,
		.pcs_num = ARRAY_SIZE(sm8150_ufsphy_hs_g4_pcs),
		.max_gear = UFS_HS_G4,
	},
	.vreg_list  = sm8250_ufsphy_vreg_l,
	.num_vregs  = ARRAY_SIZE(sm8250_ufsphy_vreg_l),
	.regs   = ufsphy_v4_regs_layout,
};

static const struct qmp_phy_cfg sm8350_ufsphy_cfg = {
	.lanes   = 2,

	.offsets  = &qmp_ufs_offsets,
	.max_supported_gear = UFS_HS_G4,

	.tbls = {
		.serdes  = sm8350_ufsphy_serdes,
		.serdes_num = ARRAY_SIZE(sm8350_ufsphy_serdes),
		.tx  = sm8350_ufsphy_tx,
		.tx_num  = ARRAY_SIZE(sm8350_ufsphy_tx),
		.rx  = sm8350_ufsphy_rx,
		.rx_num  = ARRAY_SIZE(sm8350_ufsphy_rx),
		.pcs  = sm8350_ufsphy_pcs,
		.pcs_num = ARRAY_SIZE(sm8350_ufsphy_pcs),
	},
	.tbls_hs_b = {
		.serdes  = sm8350_ufsphy_hs_b_serdes,
		.serdes_num = ARRAY_SIZE(sm8350_ufsphy_hs_b_serdes),
	},
	.tbls_hs_overlay[0] = {
		.tx  = sm8350_ufsphy_g4_tx,
		.tx_num  = ARRAY_SIZE(sm8350_ufsphy_g4_tx),
		.rx  = sm8350_ufsphy_g4_rx,
		.rx_num  = ARRAY_SIZE(sm8350_ufsphy_g4_rx),
		.pcs  = sm8350_ufsphy_g4_pcs,
		.pcs_num = ARRAY_SIZE(sm8350_ufsphy_g4_pcs),
		.max_gear = UFS_HS_G4,
	},
	.vreg_list  = sm8350_ufsphy_vreg_l,
	.num_vregs  = ARRAY_SIZE(sm8350_ufsphy_vreg_l),
	.regs   = ufsphy_v5_regs_layout,
};

static const struct qmp_phy_cfg sm8450_ufsphy_cfg = {
	.lanes   = 2,

	.offsets  = &qmp_ufs_offsets,
	.max_supported_gear = UFS_HS_G4,

	.tbls = {
		.serdes  = sm8350_ufsphy_serdes,
		.serdes_num = ARRAY_SIZE(sm8350_ufsphy_serdes),
		.tx  = sm8350_ufsphy_tx,
		.tx_num  = ARRAY_SIZE(sm8350_ufsphy_tx),
		.rx  = sm8350_ufsphy_rx,
		.rx_num  = ARRAY_SIZE(sm8350_ufsphy_rx),
		.pcs  = sm8350_ufsphy_pcs,
		.pcs_num = ARRAY_SIZE(sm8350_ufsphy_pcs),
	},
	.tbls_hs_b = {
		.serdes  = sm8350_ufsphy_hs_b_serdes,
		.serdes_num = ARRAY_SIZE(sm8350_ufsphy_hs_b_serdes),
	},
	.tbls_hs_overlay[0] = {
		.tx  = sm8350_ufsphy_g4_tx,
		.tx_num  = ARRAY_SIZE(sm8350_ufsphy_g4_tx),
		.rx  = sm8350_ufsphy_g4_rx,
		.rx_num  = ARRAY_SIZE(sm8350_ufsphy_g4_rx),
		.pcs  = sm8350_ufsphy_g4_pcs,
		.pcs_num = ARRAY_SIZE(sm8350_ufsphy_g4_pcs),
		.max_gear = UFS_HS_G4,
	},
	.vreg_list  = sm8450_ufsphy_vreg_l,
	.num_vregs  = ARRAY_SIZE(sm8450_ufsphy_vreg_l),
	.regs   = ufsphy_v5_regs_layout,
};

static const struct qmp_phy_cfg sm8475_ufsphy_cfg = {
	.lanes   = 2,

	.offsets  = &qmp_ufs_offsets_v6,
	.max_supported_gear = UFS_HS_G4,

	.tbls = {
		.serdes  = sm8475_ufsphy_serdes,
		.serdes_num = ARRAY_SIZE(sm8475_ufsphy_serdes),
		.tx  = sm8550_ufsphy_tx,
		.tx_num  = ARRAY_SIZE(sm8550_ufsphy_tx),
		.rx  = sm8550_ufsphy_rx,
		.rx_num  = ARRAY_SIZE(sm8550_ufsphy_rx),
		.pcs  = sm8550_ufsphy_pcs,
		.pcs_num = ARRAY_SIZE(sm8550_ufsphy_pcs),
	},
	.tbls_hs_b = {
		.serdes  = sm8550_ufsphy_hs_b_serdes,
		.serdes_num = ARRAY_SIZE(sm8550_ufsphy_hs_b_serdes),
	},
	.tbls_hs_overlay[0] = {
		.serdes  = sm8475_ufsphy_g4_serdes,
		.serdes_num = ARRAY_SIZE(sm8475_ufsphy_g4_serdes),
		.tx  = sm8550_ufsphy_g4_tx,
		.tx_num  = ARRAY_SIZE(sm8550_ufsphy_g4_tx),
		.rx  = sm8550_ufsphy_g4_rx,
		.rx_num  = ARRAY_SIZE(sm8550_ufsphy_g4_rx),
		.pcs  = sm8475_ufsphy_g4_pcs,
		.pcs_num = ARRAY_SIZE(sm8475_ufsphy_g4_pcs),
		.max_gear = UFS_HS_G4,
	},
	.vreg_list  = sm8475_ufsphy_vreg_l,
	.num_vregs  = ARRAY_SIZE(sm8475_ufsphy_vreg_l),
	.regs   = ufsphy_v6_regs_layout,
};

#define QMP_UFS_SM8550_MIN_RESOURCE_SIZE 0x2000U

static const struct qmp_phy_cfg sm8550_ufsphy_cfg = {
	.lanes   = 2,

	.offsets  = &qmp_ufs_offsets_v6,
	.max_supported_gear = UFS_HS_G5,
	.min_resource_size = QMP_UFS_SM8550_MIN_RESOURCE_SIZE,

	.tbls = {
		.serdes  = sm8550_ufsphy_serdes,
		.serdes_num = ARRAY_SIZE(sm8550_ufsphy_serdes),
		.tx  = sm8550_ufsphy_tx,
		.tx_num  = ARRAY_SIZE(sm8550_ufsphy_tx),
		.rx  = sm8550_ufsphy_rx,
		.rx_num  = ARRAY_SIZE(sm8550_ufsphy_rx),
		.pcs  = sm8550_ufsphy_pcs,
		.pcs_num = ARRAY_SIZE(sm8550_ufsphy_pcs),
	},
	.tbls_hs_b = {
		.serdes  = sm8550_ufsphy_hs_b_serdes,
		.serdes_num = ARRAY_SIZE(sm8550_ufsphy_hs_b_serdes),
	},
	.tbls_hs_overlay[0] = {
		.serdes  = sm8550_ufsphy_g4_serdes,
		.serdes_num = ARRAY_SIZE(sm8550_ufsphy_g4_serdes),
		.tx  = sm8550_ufsphy_g4_tx,
		.tx_num  = ARRAY_SIZE(sm8550_ufsphy_g4_tx),
		.rx  = sm8550_ufsphy_g4_rx,
		.rx_num  = ARRAY_SIZE(sm8550_ufsphy_g4_rx),
		.pcs  = sm8550_ufsphy_g4_pcs,
		.pcs_num = ARRAY_SIZE(sm8550_ufsphy_g4_pcs),
		.max_gear = UFS_HS_G4,
	},
	.tbls_hs_overlay[1] = {
		.serdes  = sm8550_ufsphy_g5_serdes,
		.serdes_num = ARRAY_SIZE(sm8550_ufsphy_g5_serdes),
		.rx  = sm8550_ufsphy_g5_rx,
		.rx_num  = ARRAY_SIZE(sm8550_ufsphy_g5_rx),
		.pcs  = sm8550_ufsphy_g5_pcs,
		.pcs_num = ARRAY_SIZE(sm8550_ufsphy_g5_pcs),
		.max_gear = UFS_HS_G5,
	},
	.vreg_list  = sm8550_ufsphy_vreg_l,
	.num_vregs  = ARRAY_SIZE(sm8550_ufsphy_vreg_l),
	.regs   = ufsphy_v6_regs_layout,
};

static const struct qmp_phy_cfg sm8650_ufsphy_cfg = {
	.lanes   = 2,

	.offsets  = &qmp_ufs_offsets_v6,
	.max_supported_gear = UFS_HS_G5,

	.tbls = {
		.serdes  = sm8650_ufsphy_serdes,
		.serdes_num = ARRAY_SIZE(sm8650_ufsphy_serdes),
		.tx  = sm8650_ufsphy_tx,
		.tx_num  = ARRAY_SIZE(sm8650_ufsphy_tx),
		.rx  = sm8650_ufsphy_rx,
		.rx_num  = ARRAY_SIZE(sm8650_ufsphy_rx),
		.pcs  = sm8650_ufsphy_pcs,
		.pcs_num = ARRAY_SIZE(sm8650_ufsphy_pcs),
	},
	.tbls_hs_overlay[0] = {
		.pcs  = sm8650_ufsphy_g4_pcs,
		.pcs_num = ARRAY_SIZE(sm8650_ufsphy_g4_pcs),
		.max_gear = UFS_HS_G4,
	},
	.tbls_hs_overlay[1] = {
		.pcs  = sm8650_ufsphy_g5_pcs,
		.pcs_num = ARRAY_SIZE(sm8650_ufsphy_g5_pcs),
		.max_gear = UFS_HS_G5,
	},

	.vreg_list  = sm8650_ufsphy_vreg_l,
	.num_vregs  = ARRAY_SIZE(sm8650_ufsphy_vreg_l),
	.regs   = ufsphy_v6_regs_layout,
};

static const struct qmp_phy_cfg eliza_ufsphy_cfg = {
	.lanes   = 2,

	.offsets  = &qmp_ufs_offsets_v6,
	.max_supported_gear = UFS_HS_G5,

	.tbls = {
		.serdes  = sm8650_ufsphy_serdes,
		.serdes_num = ARRAY_SIZE(sm8650_ufsphy_serdes),
		.tx  = sm8650_ufsphy_tx,
		.tx_num  = ARRAY_SIZE(sm8650_ufsphy_tx),
		.rx  = eliza_ufsphy_rx,
		.rx_num  = ARRAY_SIZE(eliza_ufsphy_rx),
		.pcs  = eliza_ufsphy_pcs,
		.pcs_num = ARRAY_SIZE(eliza_ufsphy_pcs),
	},
	.tbls_hs_b = {
		.pcs  = eliza_ufsphy_hs_b_pcs,
		.pcs_num = ARRAY_SIZE(eliza_ufsphy_hs_b_pcs),
	},
	.tbls_hs_overlay[0] = {
		.pcs  = sm8650_ufsphy_g4_pcs,
		.pcs_num = ARRAY_SIZE(sm8650_ufsphy_g4_pcs),
		.max_gear = UFS_HS_G4,
	},
	.tbls_hs_overlay[1] = {
		.pcs  = sm8650_ufsphy_g5_pcs,
		.pcs_num = ARRAY_SIZE(sm8650_ufsphy_g5_pcs),
		.max_gear = UFS_HS_G5,
	},

	.vreg_list  = sm8650_ufsphy_vreg_l,
	.num_vregs  = ARRAY_SIZE(sm8650_ufsphy_vreg_l),
	.regs   = ufsphy_v6_regs_layout,
};

static const struct qmp_phy_cfg sm8750_ufsphy_cfg = {
	.lanes   = 2,

	.offsets  = &qmp_ufs_offsets_v6,
	.max_supported_gear = UFS_HS_G5,

	.tbls = {
		.serdes  = sm8750_ufsphy_serdes,
		.serdes_num = ARRAY_SIZE(sm8750_ufsphy_serdes),
		.tx  = sm8750_ufsphy_tx,
		.tx_num  = ARRAY_SIZE(sm8750_ufsphy_tx),
		.rx  = sm8750_ufsphy_rx,
		.rx_num  = ARRAY_SIZE(sm8750_ufsphy_rx),
		.pcs  = sm8750_ufsphy_pcs,
		.pcs_num = ARRAY_SIZE(sm8750_ufsphy_pcs),
	},

	.tbls_hs_b = {
		.pcs  = sm8750_ufsphy_hs_b_pcs,
		.pcs_num = ARRAY_SIZE(sm8750_ufsphy_hs_b_pcs),
	},

	.tbls_hs_overlay[0] = {
		.pcs  = sm8750_ufsphy_g4_pcs,
		.pcs_num = ARRAY_SIZE(sm8750_ufsphy_g4_pcs),
		.max_gear = UFS_HS_G4,
	},
	.tbls_hs_overlay[1] = {
		.pcs  = sm8650_ufsphy_g5_pcs,
		.pcs_num = ARRAY_SIZE(sm8650_ufsphy_g5_pcs),
		.max_gear = UFS_HS_G5,
	},

	.vreg_list  = sm8750_ufsphy_vreg_l,
	.num_vregs  = ARRAY_SIZE(sm8750_ufsphy_vreg_l),
	.regs   = ufsphy_v6_regs_layout,

};

#endif
