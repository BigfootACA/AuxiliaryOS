/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QMP_PCIE_DATA_KAANAPALI_IPQ8074_CONFIGS_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QMP_PCIE_DATA_KAANAPALI_IPQ8074_CONFIGS_H

#include"sm8750-sa8775p-sar2130p-tables.h"

static const struct qmp_phy_init_tbl kaanapali_qmp_gen3x2_pcie_tx_tbl[] = {
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_TX_RES_CODE_LANE_OFFSET_TX, 0x1b),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_TX_RES_CODE_LANE_OFFSET_RX, 0x14),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_TX_LANE_MODE_1, 0x00),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_TX_LANE_MODE_2, 0x40),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_TX_LANE_MODE_3, 0x00),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_TX_TRAN_DRVR_EMP_EN, 0x04),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_TX_TX_BAND0, 0x05),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_TX_TX_BAND1, 0x00),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_TX_SEL_10B_8B, 0x07),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_TX_SEL_20B_10B, 0x1f),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_TX_PARRATE_REC_DETECT_IDLE_EN, 0x90),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_TX_TX_ADAPT_POST_THRESH1, 0x02),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_TX_TX_ADAPT_POST_THRESH2, 0x0d),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_TX_EQ_RCF_CTRL_RATE3, 0x53),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_TX_EQ_RCF_CTRL_RATE4, 0x54),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_TX_PHPRE_CTRL, 0x20),
};

static const struct qmp_phy_init_tbl kaanapali_qmp_gen3x2_pcie_rx_tbl[] = {
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_UCDR_FO_GAIN_RATE4, 0x0b),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_UCDR_SO_GAIN_RATE3, 0x04),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_UCDR_SO_GAIN_RATE4, 0x05),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_UCDR_PI_CONTROLS, 0x15),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_VGA_CAL_CNTRL1, 0x00),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_VGA_CAL_MAN_VAL, 0x89),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_EQU_ADAPTOR_CNTRL4, 0x2d),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_SIGDET_ENABLES, 0x1c),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_SIGDET_LVL, 0x04),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RXCLK_DIV2_CTRL, 0x01),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_BAND_CTRL0, 0x05),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_TERM_BW_CTRL0, 0x00),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_TERM_BW_CTRL1, 0x00),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_SVS_MODE_CTRL, 0x00),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_UCDR_PI_CTRL1, 0x40),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_UCDR_PI_CTRL2, 0x42),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_UCDR_SB2_THRESH2_RATE3, 0x18),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_UCDR_SB2_GAIN1_RATE3, 0x12),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_UCDR_SB2_GAIN2_RATE3, 0x18),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_MODE_RATE_0_1_B0, 0xc2),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_MODE_RATE_0_1_B1, 0xc2),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_MODE_RATE_0_1_B2, 0x18),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_MODE_RATE_0_1_B4, 0x0f),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_MODE_RATE_0_1_B7, 0x62),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_MODE_RATE3_B0, 0xe4),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_MODE_RATE3_B1, 0x63),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_MODE_RATE3_B2, 0xd8),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_MODE_RATE3_B3, 0x99),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_MODE_RATE3_B4, 0x67),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_MODE_RATE4_SA_B0, 0xa4),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_MODE_RATE4_SA_B1, 0xa4),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_MODE_RATE4_SA_B2, 0x28),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_MODE_RATE4_SA_B3, 0x9f),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_MODE_RATE4_SA_B4, 0x48),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_RX_MODE_RATE4_SA_B5, 0x24),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_Q_PI_INTRINSIC_BIAS_RATE32, 0x01),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_Q_PI_INTRINSIC_BIAS_RATE4, 0x00),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_EOM_MAX_ERR_LIMIT_LSB, 0xff),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_EOM_MAX_ERR_LIMIT_MSB, 0xff),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_AUXDATA_BIN_RATE23, 0x30),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_AUXDATA_BIN_RATE4, 0x03),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_VTHRESH_CAL_MAN_VAL_RATE3, 0x1f),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_VTHRESH_CAL_MAN_VAL_RATE4, 0x1f),
	QMP_PHY_INIT_CFG(QSERDES_V8_PCIE_RX_GM_CAL, 0x0d),
};

static const struct qmp_phy_init_tbl kaanapali_qmp_gen3x2_pcie_pcs_tbl[] = {
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_G12S1_TXDEEMPH_M6DB, 0x17),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_G3S2_PRE_GAIN, 0x2e),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_RX_SIGDET_LVL, 0xcc),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_ELECIDLE_DLY_SEL, 0x40),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_PCS_TX_RX_CONFIG1, 0x04),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_PCS_TX_RX_CONFIG2, 0x02),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_EQ_CONFIG4, 0x00),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_EQ_CONFIG5, 0x22),
};

static const struct qmp_phy_init_tbl kaanapali_qmp_gen3x2_pcie_pcs_misc_tbl[] = {
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_TX_RX_CONFIG, 0xc0),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_POWER_STATE_CONFIG2, 0x1d),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_ENDPOINT_REFCLK_DRIVE, 0xc1),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_OSC_DTCT_ACTIONS, 0x00),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_EQ_CONFIG1, 0x16),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_G3_RXEQEVAL_TIME, 0x27),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_G4_RXEQEVAL_TIME, 0x27),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_G4_EQ_CONFIG5, 0x02),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_G4_PRE_GAIN, 0x2e),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_RX_MARGINING_CONFIG1, 0x03),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_RX_MARGINING_CONFIG3, 0x28),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_RX_MARGINING_CONFIG5, 0x0f),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_G3_FOM_EQ_CONFIG5, 0xf2),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_G4_FOM_EQ_CONFIG5, 0xf2),
	QMP_PHY_INIT_CFG(QPHY_PCIE_V8_PCS_POWER_STATE_CONFIG6, 0x1f),
};

/* list of clocks required by phy */
static const char * const qmp_pciephy_clk_l[] = {
	"aux", "cfg_ahb", "ref", "refgen", "rchng", "phy_aux",
};

/* list of regulators */
static const char * const qmp_phy_vreg_l[] = {
	"vdda-phy", "vdda-pll",
};

static const char * const sm8550_qmp_phy_vreg_l[] = {
	"vdda-phy", "vdda-pll", "vdda-qref",
};

/* list of resets */
static const char * const ipq8074_pciephy_reset_l[] = {
	"phy", "common",
};

static const char * const sdm845_pciephy_reset_l[] = {
	"phy",
};

static const struct qmp_pcie_offsets qmp_pcie_offsets_qhp = {
	.serdes  = 0,
	.pcs  = 0x1800,
	.tx  = 0x0800,
	/* no .rx for QHP */
};

static const struct qmp_pcie_offsets qmp_pcie_offsets_v2 = {
	.serdes  = 0,
	.pcs  = 0x0800,
	.tx  = 0x0200,
	.rx  = 0x0400,
};

static const struct qmp_pcie_offsets qmp_pcie_offsets_v3 = {
	.serdes  = 0,
	.pcs  = 0x0800,
	.pcs_misc = 0x0600,
	.tx  = 0x0200,
	.rx  = 0x0400,
};

static const struct qmp_pcie_offsets qmp_pcie_offsets_v4x1 = {
	.serdes  = 0,
	.pcs  = 0x0800,
	.pcs_misc = 0x0c00,
	.tx  = 0x0200,
	.rx  = 0x0400,
};

static const struct qmp_pcie_offsets qmp_pcie_offsets_v4x2 = {
	.serdes  = 0,
	.pcs  = 0x0a00,
	.pcs_misc = 0x0e00,
	.tx  = 0x0200,
	.rx  = 0x0400,
	.tx2  = 0x0600,
	.rx2  = 0x0800,
};

static const struct qmp_pcie_offsets qmp_pcie_offsets_v4_20 = {
	.serdes  = 0x1000,
	.pcs  = 0x1200,
	.pcs_misc = 0x1600,
	.pcs_lane1 = 0x1e00,
	.tx  = 0x0000,
	.rx  = 0x0200,
	.tx2  = 0x0800,
	.rx2  = 0x0a00,
};

static const struct qmp_pcie_offsets qmp_pcie_offsets_v5 = {
	.serdes  = 0,
	.pcs  = 0x0200,
	.pcs_misc = 0x0600,
	.tx  = 0x0e00,
	.rx  = 0x1000,
	.tx2  = 0x1600,
	.rx2  = 0x1800,
};

static const struct qmp_pcie_offsets qmp_pcie_offsets_ipq9574 = {
	.serdes         = 0,
	.pcs            = 0x1000,
	.pcs_misc       = 0x1400,
	.tx             = 0x0200,
	.rx             = 0x0400,
	.tx2            = 0x0600,
	.rx2            = 0x0800,
};

static const struct qmp_pcie_offsets qmp_pcie_offsets_v5_20 = {
	.serdes  = 0x1000,
	.pcs  = 0x1200,
	.pcs_misc = 0x1400,
	.pcs_lane1 = 0x1e00,
	.tx  = 0x0000,
	.rx  = 0x0200,
	.tx2  = 0x0800,
	.rx2  = 0x0a00,
	.ln_shrd = 0x0e00,
};

static const struct qmp_pcie_offsets qmp_pcie_offsets_v5_30 = {
	.serdes  = 0x2000,
	.pcs  = 0x2200,
	.pcs_misc = 0x2400,
	.tx  = 0x0,
	.rx  = 0x0200,
	.tx2  = 0x3800,
	.rx2  = 0x3a00,
};

static const struct qmp_pcie_offsets qmp_pcie_offsets_v7 = {
	.serdes  = 0x0,
	.pcs  = 0x400,
	.pcs_misc = 0x800,
	.tx  = 0x1000,
	.rx  = 0x1200,
	.tx2  = 0x1800,
	.rx2  = 0x1a00,
};

static const struct qmp_pcie_offsets qmp_pcie_offsets_v6_20 = {
	.serdes  = 0x1000,
	.pcs  = 0x1200,
	.pcs_misc = 0x1400,
	.tx  = 0x0000,
	.rx  = 0x0200,
	.tx2  = 0x0800,
	.rx2  = 0x0a00,
	.ln_shrd = 0x0e00,
};

static const struct qmp_pcie_offsets qmp_pcie_offsets_v6_30 = {
	.serdes  = 0x8800,
	.pcs  = 0x9000,
	.pcs_misc = 0x9800,
	.tx  = 0x0000,
	.rx  = 0x0200,
	.txz  = 0xe000,
	.rxz  = 0xe200,
	.ln_shrd = 0x8000,
};

static const struct qmp_pcie_offsets qmp_pcie_offsets_v8_0 = {
	.serdes  = 0x1000,
	.pcs  = 0x1400,
	.pcs_misc = 0x1800,
	.tx  = 0x0000,
	.rx  = 0x0200,
	.tx2  = 0x0800,
	.rx2  = 0x0a00,
};

static const struct qmp_pcie_offsets qmp_pcie_offsets_v8_50 = {
	.serdes     = 0x8000,
	.pcs        = 0x9000,
	.txrxz      = 0xd000,
};

static const struct qmp_phy_cfg ipq8074_pciephy_cfg = {
	.lanes   = 1,

	.offsets  = &qmp_pcie_offsets_v2,

	.tbls = {
		.serdes  = ipq8074_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(ipq8074_pcie_serdes_tbl),
		.tx  = ipq8074_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(ipq8074_pcie_tx_tbl),
		.rx  = ipq8074_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(ipq8074_pcie_rx_tbl),
		.pcs  = ipq8074_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(ipq8074_pcie_pcs_tbl),
	},
	.reset_list  = ipq8074_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(ipq8074_pciephy_reset_l),
	.vreg_list  = NULL,
	.num_vregs  = 0,
	.regs   = pciephy_v2_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
};

static const struct qmp_phy_cfg ipq8074_pciephy_gen3_cfg = {
	.lanes   = 1,

	.offsets  = &qmp_pcie_offsets_v4x1,

	.tbls = {
		.serdes  = ipq8074_pcie_gen3_serdes_tbl,
		.serdes_num = ARRAY_SIZE(ipq8074_pcie_gen3_serdes_tbl),
		.tx  = ipq8074_pcie_gen3_tx_tbl,
		.tx_num  = ARRAY_SIZE(ipq8074_pcie_gen3_tx_tbl),
		.rx  = ipq8074_pcie_gen3_rx_tbl,
		.rx_num  = ARRAY_SIZE(ipq8074_pcie_gen3_rx_tbl),
		.pcs  = ipq8074_pcie_gen3_pcs_tbl,
		.pcs_num = ARRAY_SIZE(ipq8074_pcie_gen3_pcs_tbl),
		.pcs_misc = ipq8074_pcie_gen3_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(ipq8074_pcie_gen3_pcs_misc_tbl),
	},
	.reset_list  = ipq8074_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(ipq8074_pciephy_reset_l),
	.vreg_list  = NULL,
	.num_vregs  = 0,
	.regs   = pciephy_v4_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,

	.pipe_clock_rate = 250000000,
};

static const struct qmp_phy_cfg ipq6018_pciephy_cfg = {
	.lanes   = 1,

	.offsets  = &qmp_pcie_offsets_v4x1,

	.tbls = {
		.serdes  = ipq6018_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(ipq6018_pcie_serdes_tbl),
		.tx  = ipq6018_pcie_tx_tbl,
		.tx_num  = ARRAY_SIZE(ipq6018_pcie_tx_tbl),
		.rx  = ipq6018_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(ipq6018_pcie_rx_tbl),
		.pcs  = ipq6018_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(ipq6018_pcie_pcs_tbl),
		.pcs_misc = ipq6018_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(ipq6018_pcie_pcs_misc_tbl),
	},
	.reset_list  = ipq8074_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(ipq8074_pciephy_reset_l),
	.vreg_list  = NULL,
	.num_vregs  = 0,
	.regs   = pciephy_v4_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
};

static const struct qmp_phy_cfg ipq9574_gen3x1_pciephy_cfg = {
	.lanes   = 1,

	.offsets  = &qmp_pcie_offsets_v4x1,

	.tbls = {
		.serdes  = ipq9574_gen3x1_pcie_serdes_tbl,
		.serdes_num = ARRAY_SIZE(ipq9574_gen3x1_pcie_serdes_tbl),
		.tx  = ipq8074_pcie_gen3_tx_tbl,
		.tx_num  = ARRAY_SIZE(ipq8074_pcie_gen3_tx_tbl),
		.rx  = ipq9574_pcie_rx_tbl,
		.rx_num  = ARRAY_SIZE(ipq9574_pcie_rx_tbl),
		.pcs  = ipq9574_gen3x1_pcie_pcs_tbl,
		.pcs_num = ARRAY_SIZE(ipq9574_gen3x1_pcie_pcs_tbl),
		.pcs_misc = ipq9574_gen3x1_pcie_pcs_misc_tbl,
		.pcs_misc_num = ARRAY_SIZE(ipq9574_gen3x1_pcie_pcs_misc_tbl),
	},
	.reset_list  = ipq8074_pciephy_reset_l,
	.num_resets  = ARRAY_SIZE(ipq8074_pciephy_reset_l),
	.vreg_list  = NULL,
	.num_vregs  = 0,
	.regs   = pciephy_v4_regs_layout,

	.pwrdn_ctrl  = SW_PWRDN | REFCLK_DRV_DSBL,
	.phy_status  = PHYSTATUS,
	.pipe_clock_rate = 250000000,
};

#endif
