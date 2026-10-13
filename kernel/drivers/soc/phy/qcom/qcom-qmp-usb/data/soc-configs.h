/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QMP_USB_SOC_CONFIGS_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QMP_USB_SOC_CONFIGS_H

#include"../qcom-qmp-usb.h"
#include"legacy-tables.h"
#include"v3-v5-tables.h"
#include"v6-v7-tables.h"
/* Clocks, resets, offsets, regulators and compatible configurations. */

/* list of clocks required by phy */
static const char * const qmp_usb_phy_clk_l[] = {
	"aux", "cfg_ahb", "ref", "com_aux",
};

/* list of resets */
static const char * const usb3phy_legacy_reset_l[] = {
	"phy", "common",
};

static const char * const usb3phy_reset_l[] = {
	"phy_phy", "phy",
};

/* list of regulators */
static const struct regulator_bulk_data qmp_phy_vreg_l[] = {
	{ .supply = "vdda-phy", .init_load_uA = 21800, },
	{ .supply = "vdda-pll", .init_load_uA = 36000, },
};

static const struct qmp_usb_offsets qmp_usb_offsets_v3 = {
	.serdes  = 0,
	.pcs  = 0x800,
	.pcs_misc = 0x600,
	.tx  = 0x200,
	.rx  = 0x400,
};

static const struct qmp_usb_offsets qmp_usb_offsets_ipq9574 = {
	.serdes  = 0,
	.pcs  = 0x800,
	.pcs_usb = 0x800,
	.tx  = 0x200,
	.rx  = 0x400,
};

static const struct qmp_usb_offsets qmp_usb_offsets_v3_msm8996 = {
	.serdes  = 0,
	.pcs  = 0x600,
	.tx  = 0x200,
	.rx  = 0x400,
};

static const struct qmp_usb_offsets qmp_usb_offsets_v4 = {
	.serdes  = 0,
	.pcs  = 0x0800,
	.pcs_usb = 0x0e00,
	.tx  = 0x0200,
	.rx  = 0x0400,
};

static const struct qmp_usb_offsets qmp_usb_offsets_v5 = {
	.serdes  = 0,
	.pcs  = 0x0200,
	.pcs_usb = 0x1200,
	.tx  = 0x0e00,
	.rx  = 0x1000,
};

static const struct qmp_usb_offsets qmp_usb_offsets_v6 = {
	.serdes  = 0,
	.pcs  = 0x0200,
	.pcs_usb = 0x1200,
	.tx  = 0x0e00,
	.rx  = 0x1000,
};

static const struct qmp_usb_offsets qmp_usb_offsets_v7 = {
	.serdes  = 0,
	.pcs  = 0x0200,
	.pcs_usb = 0x1200,
	.tx  = 0x0e00,
	.rx  = 0x1000,
};

static const struct qmp_usb_offsets qmp_usb_offsets_v8 = {
	.serdes  = 0,
	.pcs  = 0x0400,
	.pcs_usb = 0x1200,
	.tx  = 0x0e00,
	.rx  = 0x1000,
};

static const struct qmp_phy_cfg ipq6018_usb3phy_cfg = {
	.offsets  = &qmp_usb_offsets_v3,

	.serdes_tbl  = ipq9574_usb3_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(ipq9574_usb3_serdes_tbl),
	.tx_tbl   = msm8996_usb3_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(msm8996_usb3_tx_tbl),
	.rx_tbl   = ipq8074_usb3_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(ipq8074_usb3_rx_tbl),
	.pcs_tbl  = ipq8074_usb3_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(ipq8074_usb3_pcs_tbl),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v3_usb3phy_regs_layout,
};

static const struct qmp_phy_cfg ipq8074_usb3phy_cfg = {
	.offsets  = &qmp_usb_offsets_v3,

	.serdes_tbl  = ipq8074_usb3_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(ipq8074_usb3_serdes_tbl),
	.tx_tbl   = msm8996_usb3_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(msm8996_usb3_tx_tbl),
	.rx_tbl   = ipq8074_usb3_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(ipq8074_usb3_rx_tbl),
	.pcs_tbl  = ipq8074_usb3_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(ipq8074_usb3_pcs_tbl),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v3_usb3phy_regs_layout,
};

static const struct qmp_phy_cfg ipq9574_usb3phy_cfg = {
	.offsets  = &qmp_usb_offsets_ipq9574,

	.serdes_tbl  = ipq9574_usb3_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(ipq9574_usb3_serdes_tbl),
	.tx_tbl   = ipq9574_usb3_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(ipq9574_usb3_tx_tbl),
	.rx_tbl   = ipq9574_usb3_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(ipq9574_usb3_rx_tbl),
	.pcs_tbl  = ipq9574_usb3_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(ipq9574_usb3_pcs_tbl),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v3_usb3phy_regs_layout,
};

static const struct qmp_phy_cfg msm8996_usb3phy_cfg = {
	.offsets  = &qmp_usb_offsets_v3_msm8996,

	.serdes_tbl  = msm8996_usb3_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(msm8996_usb3_serdes_tbl),
	.tx_tbl   = msm8996_usb3_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(msm8996_usb3_tx_tbl),
	.rx_tbl   = msm8996_usb3_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(msm8996_usb3_rx_tbl),
	.pcs_tbl  = msm8996_usb3_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(msm8996_usb3_pcs_tbl),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v2_usb3phy_regs_layout,
};

static const struct qmp_phy_cfg qdu1000_usb3_uniphy_cfg = {
	.offsets  = &qmp_usb_offsets_v5,

	.serdes_tbl  = sm8150_usb3_uniphy_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(sm8150_usb3_uniphy_serdes_tbl),
	.tx_tbl   = sm8350_usb3_uniphy_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(sm8350_usb3_uniphy_tx_tbl),
	.rx_tbl   = sm8350_usb3_uniphy_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(sm8350_usb3_uniphy_rx_tbl),
	.pcs_tbl  = qdu1000_usb3_uniphy_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(qdu1000_usb3_uniphy_pcs_tbl),
	.pcs_usb_tbl  = qdu1000_usb3_uniphy_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(qdu1000_usb3_uniphy_pcs_usb_tbl),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v4_usb3phy_regs_layout,
	.pcs_usb_offset  = 0x1000,

	.has_pwrdn_delay = true,
};

static const struct qmp_phy_cfg sa8775p_usb3_uniphy_cfg = {
	.offsets  = &qmp_usb_offsets_v5,

	.serdes_tbl  = sc8280xp_usb3_uniphy_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(sc8280xp_usb3_uniphy_serdes_tbl),
	.tx_tbl   = sc8280xp_usb3_uniphy_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(sc8280xp_usb3_uniphy_tx_tbl),
	.rx_tbl   = sc8280xp_usb3_uniphy_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(sc8280xp_usb3_uniphy_rx_tbl),
	.pcs_tbl  = sa8775p_usb3_uniphy_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(sa8775p_usb3_uniphy_pcs_tbl),
	.pcs_usb_tbl  = sa8775p_usb3_uniphy_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(sa8775p_usb3_uniphy_pcs_usb_tbl),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v5_usb3phy_regs_layout,
};

static const struct qmp_phy_cfg qcs8300_usb3_uniphy_cfg = {
	.offsets  = &qmp_usb_offsets_v5,

	.serdes_tbl  = sc8280xp_usb3_uniphy_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(sc8280xp_usb3_uniphy_serdes_tbl),
	.tx_tbl   = qcs8300_usb3_uniphy_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(qcs8300_usb3_uniphy_tx_tbl),
	.rx_tbl   = qcs8300_usb3_uniphy_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(qcs8300_usb3_uniphy_rx_tbl),
	.pcs_tbl  = sa8775p_usb3_uniphy_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(sa8775p_usb3_uniphy_pcs_tbl),
	.pcs_usb_tbl  = sa8775p_usb3_uniphy_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(sa8775p_usb3_uniphy_pcs_usb_tbl),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v5_usb3phy_regs_layout,
};

static const struct qmp_phy_cfg sc8280xp_usb3_uniphy_cfg = {
	.offsets  = &qmp_usb_offsets_v5,

	.serdes_tbl  = sc8280xp_usb3_uniphy_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(sc8280xp_usb3_uniphy_serdes_tbl),
	.tx_tbl   = sc8280xp_usb3_uniphy_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(sc8280xp_usb3_uniphy_tx_tbl),
	.rx_tbl   = sc8280xp_usb3_uniphy_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(sc8280xp_usb3_uniphy_rx_tbl),
	.pcs_tbl  = sc8280xp_usb3_uniphy_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(sc8280xp_usb3_uniphy_pcs_tbl),
	.pcs_usb_tbl  = sc8280xp_usb3_uniphy_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(sc8280xp_usb3_uniphy_pcs_usb_tbl),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v5_usb3phy_regs_layout,
};

static const struct qmp_phy_cfg qmp_v3_usb3_uniphy_cfg = {
	.offsets  = &qmp_usb_offsets_v3,

	.serdes_tbl  = qmp_v3_usb3_uniphy_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(qmp_v3_usb3_uniphy_serdes_tbl),
	.tx_tbl   = qmp_v3_usb3_uniphy_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(qmp_v3_usb3_uniphy_tx_tbl),
	.rx_tbl   = qmp_v3_usb3_uniphy_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(qmp_v3_usb3_uniphy_rx_tbl),
	.pcs_tbl  = qmp_v3_usb3_uniphy_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(qmp_v3_usb3_uniphy_pcs_tbl),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v3_usb3phy_regs_layout,

	.has_pwrdn_delay = true,
};

static const struct qmp_phy_cfg sm8150_usb3_uniphy_cfg = {
	.offsets  = &qmp_usb_offsets_v4,

	.serdes_tbl  = sm8150_usb3_uniphy_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(sm8150_usb3_uniphy_serdes_tbl),
	.tx_tbl   = sm8150_usb3_uniphy_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(sm8150_usb3_uniphy_tx_tbl),
	.rx_tbl   = sm8150_usb3_uniphy_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(sm8150_usb3_uniphy_rx_tbl),
	.pcs_tbl  = sm8150_usb3_uniphy_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(sm8150_usb3_uniphy_pcs_tbl),
	.pcs_usb_tbl  = sm8150_usb3_uniphy_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(sm8150_usb3_uniphy_pcs_usb_tbl),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v4_usb3phy_regs_layout,
	.pcs_usb_offset  = 0x600,

	.has_pwrdn_delay = true,
};

static const struct qmp_phy_cfg sm8250_usb3_uniphy_cfg = {
	.offsets  = &qmp_usb_offsets_v4,

	.serdes_tbl  = sm8150_usb3_uniphy_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(sm8150_usb3_uniphy_serdes_tbl),
	.tx_tbl   = sm8250_usb3_uniphy_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(sm8250_usb3_uniphy_tx_tbl),
	.rx_tbl   = sm8250_usb3_uniphy_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(sm8250_usb3_uniphy_rx_tbl),
	.pcs_tbl  = sm8250_usb3_uniphy_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(sm8250_usb3_uniphy_pcs_tbl),
	.pcs_usb_tbl  = sm8250_usb3_uniphy_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(sm8250_usb3_uniphy_pcs_usb_tbl),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v4_usb3phy_regs_layout,
	.pcs_usb_offset  = 0x600,

	.has_pwrdn_delay = true,
};

static const struct qmp_phy_cfg sdx55_usb3_uniphy_cfg = {
	.offsets  = &qmp_usb_offsets_v4,

	.serdes_tbl  = sm8150_usb3_uniphy_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(sm8150_usb3_uniphy_serdes_tbl),
	.tx_tbl   = sdx55_usb3_uniphy_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(sdx55_usb3_uniphy_tx_tbl),
	.rx_tbl   = sdx55_usb3_uniphy_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(sdx55_usb3_uniphy_rx_tbl),
	.pcs_tbl  = sm8250_usb3_uniphy_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(sm8250_usb3_uniphy_pcs_tbl),
	.pcs_usb_tbl  = sm8250_usb3_uniphy_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(sm8250_usb3_uniphy_pcs_usb_tbl),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v4_usb3phy_regs_layout,
	.pcs_usb_offset  = 0x600,

	.has_pwrdn_delay = true,
};

static const struct qmp_phy_cfg sdx65_usb3_uniphy_cfg = {
	.offsets  = &qmp_usb_offsets_v5,

	.serdes_tbl  = sm8150_usb3_uniphy_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(sm8150_usb3_uniphy_serdes_tbl),
	.tx_tbl   = sdx65_usb3_uniphy_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(sdx65_usb3_uniphy_tx_tbl),
	.rx_tbl   = sdx65_usb3_uniphy_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(sdx65_usb3_uniphy_rx_tbl),
	.pcs_tbl  = sm8350_usb3_uniphy_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(sm8350_usb3_uniphy_pcs_tbl),
	.pcs_usb_tbl  = sm8350_usb3_uniphy_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(sm8350_usb3_uniphy_pcs_usb_tbl),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v5_usb3phy_regs_layout,
	.pcs_usb_offset  = 0x1000,

	.has_pwrdn_delay = true,
};

static const struct qmp_phy_cfg sdx75_usb3_uniphy_cfg = {
	.offsets  = &qmp_usb_offsets_v6,

	.serdes_tbl  = sdx75_usb3_uniphy_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(sdx75_usb3_uniphy_serdes_tbl),
	.tx_tbl   = sdx75_usb3_uniphy_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(sdx75_usb3_uniphy_tx_tbl),
	.rx_tbl   = sdx75_usb3_uniphy_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(sdx75_usb3_uniphy_rx_tbl),
	.pcs_tbl  = sdx75_usb3_uniphy_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(sdx75_usb3_uniphy_pcs_tbl),
	.pcs_usb_tbl  = sdx75_usb3_uniphy_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(sdx75_usb3_uniphy_pcs_usb_tbl),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v6_usb3phy_regs_layout,
	.pcs_usb_offset  = 0x1000,

	.has_pwrdn_delay = true,
};

static const struct qmp_phy_cfg sm8350_usb3_uniphy_cfg = {
	.offsets  = &qmp_usb_offsets_v5,

	.serdes_tbl  = sm8150_usb3_uniphy_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(sm8150_usb3_uniphy_serdes_tbl),
	.tx_tbl   = sm8350_usb3_uniphy_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(sm8350_usb3_uniphy_tx_tbl),
	.rx_tbl   = sm8350_usb3_uniphy_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(sm8350_usb3_uniphy_rx_tbl),
	.pcs_tbl  = sm8350_usb3_uniphy_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(sm8350_usb3_uniphy_pcs_tbl),
	.pcs_usb_tbl  = sm8350_usb3_uniphy_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(sm8350_usb3_uniphy_pcs_usb_tbl),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v5_usb3phy_regs_layout,
	.pcs_usb_offset  = 0x1000,

	.has_pwrdn_delay = true,
};

static const struct qmp_phy_cfg x1e80100_usb3_uniphy_cfg = {
	.offsets  = &qmp_usb_offsets_v7,

	.serdes_tbl  = x1e80100_usb3_uniphy_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(x1e80100_usb3_uniphy_serdes_tbl),
	.tx_tbl   = x1e80100_usb3_uniphy_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(x1e80100_usb3_uniphy_tx_tbl),
	.rx_tbl   = x1e80100_usb3_uniphy_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(x1e80100_usb3_uniphy_rx_tbl),
	.pcs_tbl  = x1e80100_usb3_uniphy_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(x1e80100_usb3_uniphy_pcs_tbl),
	.pcs_usb_tbl  = x1e80100_usb3_uniphy_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(x1e80100_usb3_uniphy_pcs_usb_tbl),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v7_usb3phy_regs_layout,
};

static const struct qmp_phy_cfg glymur_usb3_uniphy_cfg = {
	.offsets  = &qmp_usb_offsets_v8,

	.serdes_tbl  = glymur_usb3_uniphy_serdes_tbl,
	.serdes_tbl_num  = ARRAY_SIZE(glymur_usb3_uniphy_serdes_tbl),
	.tx_tbl   = glymur_usb3_uniphy_tx_tbl,
	.tx_tbl_num  = ARRAY_SIZE(glymur_usb3_uniphy_tx_tbl),
	.rx_tbl   = glymur_usb3_uniphy_rx_tbl,
	.rx_tbl_num  = ARRAY_SIZE(glymur_usb3_uniphy_rx_tbl),
	.pcs_tbl  = glymur_usb3_uniphy_pcs_tbl,
	.pcs_tbl_num  = ARRAY_SIZE(glymur_usb3_uniphy_pcs_tbl),
	.pcs_usb_tbl  = glymur_usb3_uniphy_pcs_usb_tbl,
	.pcs_usb_tbl_num = ARRAY_SIZE(glymur_usb3_uniphy_pcs_usb_tbl),
	.vreg_list  = qmp_phy_vreg_l,
	.num_vregs  = ARRAY_SIZE(qmp_phy_vreg_l),
	.regs   = qmp_v7_usb3phy_regs_layout,
};

#endif
