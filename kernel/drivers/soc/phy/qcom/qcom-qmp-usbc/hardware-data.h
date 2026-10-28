/* SPDX-License-Identifier: GPL-2.0 */
/* Common QMP USB-C register layouts and resource lists. */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QMP_USBC_HARDWARE_DATA_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QMP_USBC_HARDWARE_DATA_H

#include"qcom-qmp-usbc.h"

static const struct qmp_usbc_offsets qmp_usbc_offsets_v3={
	.serdes=0x000,
	.pcs=0xc00,
	.pcs_misc=0xa00,
	.tx=0x200,
	.rx=0x400,
	.tx2=0x600,
	.rx2=0x800,
};

static const unsigned qmp_usbc_regs_layout[QMP_USBC_QPHY_LAYOUT_SIZE]={
	[QMP_USBC_QPHY_SW_RESET]=QPHY_V3_PCS_SW_RESET,
	[QMP_USBC_QPHY_START_CTRL]=QPHY_V3_PCS_START_CONTROL,
	[QMP_USBC_QPHY_PCS_STATUS]=QPHY_V3_PCS_PCS_STATUS,
	[QMP_USBC_QPHY_PCS_AUTONOMOUS_MODE_CTRL]=
		QPHY_V3_PCS_AUTONOMOUS_MODE_CTRL,
	[QMP_USBC_QPHY_PCS_LFPS_RXTERM_IRQ_CLEAR]=
		QPHY_V3_PCS_LFPS_RXTERM_IRQ_CLEAR,
	[QMP_USBC_QPHY_PCS_POWER_DOWN_CONTROL]=
		QPHY_V3_PCS_POWER_DOWN_CONTROL,
};

static const char*const qmp_usbc_phy_clk_l[]={
	"aux","cfg_ahb","ref","com_aux",
};

static const char*const qmp_usbc_reset_list[]={
	"phy_phy","phy",
};

static const char*const qmp_usbc_legacy_reset_list[]={
	"phy","common",
};

static const struct qmp_usbc_vreg qmp_usbc_msm8998_vregs[]={
	{.supply="vdda-phy",.init_load_uA=68600},
	{.supply="vdda-pll",.init_load_uA=14200},
};

static const uint8_t qmp_usbc_tx_lane_masks[QMP_USBC_LANES]={1,2};
static const uint8_t qmp_usbc_rx_lane_masks[QMP_USBC_LANES]={1,2};

#endif
