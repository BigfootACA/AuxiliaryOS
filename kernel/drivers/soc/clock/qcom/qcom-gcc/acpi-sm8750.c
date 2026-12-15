/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* SM8750 clock branches the published devices ask for. */

#include<kernel/firmware/acpi-dt.h>
#include"acpi.h"

/*
 * Global clock controller. The index is the binding's (qcom,sm8750-gcc.h);
 * offset and bit are the register that ungates the branch. Voteable branches
 * share a register and differ only in the bit. Only branches some device
 * asks for are listed: the generator names anything it cannot place.
 */
#define GCC_AGGRE_NOC_PCIE_AXI_CLK 0
#define GCC_AGGRE_UFS_PHY_AXI_CLK 1
#define GCC_AGGRE_USB3_PRIM_AXI_CLK 3
#define GCC_CFG_NOC_USB3_PRIM_AXI_CLK 11
#define GCC_CNOC_PCIE_SF_AXI_CLK 12
#define GCC_DDRSS_PCIE_SF_QTB_CLK 14
#define GCC_DISP_HF_AXI_CLK 16
#define GCC_PCIE_0_AUX_CLK 37
#define GCC_PCIE_0_CFG_AHB_CLK 39
#define GCC_PCIE_0_MSTR_AXI_CLK 40
#define GCC_PCIE_0_SLV_AXI_CLK 45
#define GCC_PCIE_0_SLV_Q2A_AXI_CLK 46
#define GCC_QUPV3_I2C_CORE_CLK 62
#define GCC_QUPV3_I2C_S0_CLK 63
#define GCC_QUPV3_I2C_S3_CLK 69
#define GCC_QUPV3_I2C_S4_CLK 71
#define GCC_QUPV3_WRAP1_S2_CLK 92
#define GCC_QUPV3_WRAP1_S3_CLK 94
#define GCC_QUPV3_WRAP1_S4_CLK 96
#define GCC_QUPV3_WRAP1_S5_CLK 98
#define GCC_QUPV3_WRAP1_S6_CLK 100
#define GCC_QUPV3_WRAP1_S7_CLK 102
#define GCC_QUPV3_WRAP2_S0_CLK 109
#define GCC_QUPV3_WRAP2_S1_CLK 111
#define GCC_QUPV3_WRAP2_S2_CLK 113
#define GCC_QUPV3_WRAP2_S3_CLK 115
#define GCC_QUPV3_WRAP2_S5_CLK 119
#define GCC_QUPV3_WRAP2_S6_CLK 121
#define GCC_QUPV3_WRAP2_S7_CLK 123
#define GCC_QUPV3_WRAP_1_M_AHB_CLK 125
#define GCC_QUPV3_WRAP_1_S_AHB_CLK 126
#define GCC_SDCC2_AHB_CLK 131
#define GCC_SDCC2_APPS_CLK 132
#define GCC_UFS_PHY_AHB_CLK 137
#define GCC_UFS_PHY_AXI_CLK 138
#define GCC_UFS_PHY_ICE_CORE_CLK 141
#define GCC_UFS_PHY_PHY_AUX_CLK 143
#define GCC_UFS_PHY_RX_SYMBOL_0_CLK 147
#define GCC_UFS_PHY_RX_SYMBOL_1_CLK 149
#define GCC_UFS_PHY_TX_SYMBOL_0_CLK 151
#define GCC_UFS_PHY_UNIPRO_CORE_CLK 153
#define GCC_USB30_PRIM_MASTER_CLK 156
#define GCC_USB30_PRIM_MOCK_UTMI_CLK 158
#define GCC_USB30_PRIM_SLEEP_CLK 161

static const acpi_clock_branch gcc_sm8750_branches[]={
	{GCC_AGGRE_NOC_PCIE_AXI_CLK,0x52000,1U<<12},
	{GCC_CNOC_PCIE_SF_AXI_CLK,0x52008,1U<<6},
	{GCC_DDRSS_PCIE_SF_QTB_CLK,0x52000,1U<<19},
	{GCC_DISP_HF_AXI_CLK,0x27008,1U<<0},
	{GCC_PCIE_0_AUX_CLK,0x52008,1U<<3},
	{GCC_PCIE_0_CFG_AHB_CLK,0x52008,1U<<2},
	{GCC_PCIE_0_MSTR_AXI_CLK,0x52008,1U<<1},
	{GCC_PCIE_0_SLV_AXI_CLK,0x52008,1U<<0},
	{GCC_PCIE_0_SLV_Q2A_AXI_CLK,0x52008,1U<<5},
	{GCC_AGGRE_UFS_PHY_AXI_CLK,0x770f0,1U<<0},
	{GCC_AGGRE_USB3_PRIM_AXI_CLK,0x39090,1U<<0},
	{GCC_CFG_NOC_USB3_PRIM_AXI_CLK,0x3908c,1U<<0},
	{GCC_QUPV3_I2C_CORE_CLK,0x52008,1U<<8},
	{GCC_QUPV3_I2C_S0_CLK,0x52008,1U<<10},
	{GCC_QUPV3_I2C_S3_CLK,0x52008,1U<<13},
	{GCC_QUPV3_I2C_S4_CLK,0x52008,1U<<14},
	{GCC_QUPV3_WRAP1_S2_CLK,0x52008,1U<<24},
	{GCC_QUPV3_WRAP1_S3_CLK,0x52008,1U<<25},
	{GCC_QUPV3_WRAP1_S4_CLK,0x52008,1U<<26},
	{GCC_QUPV3_WRAP1_S5_CLK,0x52008,1U<<27},
	{GCC_QUPV3_WRAP1_S6_CLK,0x52008,1U<<28},
	{GCC_QUPV3_WRAP1_S7_CLK,0x52010,1U<<16},
	{GCC_QUPV3_WRAP2_S0_CLK,0x52010,1U<<4},
	{GCC_QUPV3_WRAP2_S1_CLK,0x52010,1U<<5},
	{GCC_QUPV3_WRAP2_S2_CLK,0x52010,1U<<6},
	{GCC_QUPV3_WRAP2_S3_CLK,0x52010,1U<<7},
	{GCC_QUPV3_WRAP2_S5_CLK,0x52010,1U<<9},
	{GCC_QUPV3_WRAP2_S6_CLK,0x52010,1U<<10},
	{GCC_QUPV3_WRAP2_S7_CLK,0x52010,1U<<17},
	{GCC_QUPV3_WRAP_1_M_AHB_CLK,0x52008,1U<<20},
	{GCC_QUPV3_WRAP_1_S_AHB_CLK,0x52008,1U<<21},
	{GCC_SDCC2_AHB_CLK,0x14014,1U<<0},
	{GCC_SDCC2_APPS_CLK,0x14004,1U<<0},
	{GCC_UFS_PHY_AHB_CLK,0x77028,1U<<0},
	{GCC_UFS_PHY_AXI_CLK,0x77018,1U<<0},
	{GCC_UFS_PHY_ICE_CORE_CLK,0x7707c,1U<<0},
	{GCC_UFS_PHY_PHY_AUX_CLK,0x770bc,1U<<0},
	{GCC_UFS_PHY_RX_SYMBOL_0_CLK,0x77030,1U<<0},
	{GCC_UFS_PHY_RX_SYMBOL_1_CLK,0x770d8,1U<<0},
	{GCC_UFS_PHY_TX_SYMBOL_0_CLK,0x7702c,1U<<0},
	{GCC_UFS_PHY_UNIPRO_CORE_CLK,0x7706c,1U<<0},
	{GCC_USB30_PRIM_MASTER_CLK,0x39018,1U<<0},
	{GCC_USB30_PRIM_MOCK_UTMI_CLK,0x3902c,1U<<0},
	{GCC_USB30_PRIM_SLEEP_CLK,0x39028,1U<<0},
};

/*
 * Display clock controller: what the display subsystem and its controllers
 * name. Pixel and link clocks come from root generators this does not set
 * up, so they carry a rate only if firmware lit a display before handover.
 */
#define DISP_CC_MDSS_AHB_CLK 6
#define DISP_CC_MDSS_BYTE0_CLK 8
#define DISP_CC_MDSS_BYTE0_INTF_CLK 11
#define DISP_CC_MDSS_DPTX0_AUX_CLK 16
#define DISP_CC_MDSS_DPTX0_LINK_CLK 19
#define DISP_CC_MDSS_DPTX0_LINK_INTF_CLK 22
#define DISP_CC_MDSS_DPTX0_PIXEL0_CLK 23
#define DISP_CC_MDSS_ESC0_CLK 60
#define DISP_CC_MDSS_MDP_CLK 65
#define DISP_CC_MDSS_MDP_LUT_CLK 68
#define DISP_CC_MDSS_VSYNC_CLK 79

static const acpi_clock_branch dispcc_sm8750_branches[]={
	{DISP_CC_MDSS_AHB_CLK,0x80b0,1U<<0},
	{DISP_CC_MDSS_BYTE0_CLK,0x8034,1U<<0},
	{DISP_CC_MDSS_BYTE0_INTF_CLK,0x8038,1U<<0},
	{DISP_CC_MDSS_DPTX0_AUX_CLK,0x8064,1U<<0},
	{DISP_CC_MDSS_DPTX0_LINK_CLK,0x804c,1U<<0},
	{DISP_CC_MDSS_DPTX0_LINK_INTF_CLK,0x8054,1U<<0},
	{DISP_CC_MDSS_DPTX0_PIXEL0_CLK,0x805c,1U<<0},
	{DISP_CC_MDSS_ESC0_CLK,0x8044,1U<<0},
	{DISP_CC_MDSS_MDP_CLK,0x8010,1U<<0},
	{DISP_CC_MDSS_MDP_LUT_CLK,0x8020,1U<<0},
	{DISP_CC_MDSS_VSYNC_CLK,0x8030,1U<<0},
};

/*
 * Video clock controller, kept apart so it can be left out on its own: on a
 * part firmware has not brought up, ungating does nothing and the register
 * may not answer at all.
 */
#define VIDEO_CC_MVS0_CLK 2
#define VIDEO_CC_MVS0_FREERUN_CLK 5
#define VIDEO_CC_MVS0_SHIFT_CLK 6
#define VIDEO_CC_MVS0C_CLK 7
#define VIDEO_CC_MVS0C_FREERUN_CLK 9
#define VIDEO_CC_MVS0C_SHIFT_CLK 10

static const acpi_clock_branch videocc_sm8750_branches[]={
	{VIDEO_CC_MVS0_CLK,0x807c,1U<<0},
	{VIDEO_CC_MVS0_FREERUN_CLK,0x808c,1U<<0},
	{VIDEO_CC_MVS0_SHIFT_CLK,0x80d8,1U<<0},
	{VIDEO_CC_MVS0C_CLK,0x804c,1U<<0},
	{VIDEO_CC_MVS0C_FREERUN_CLK,0x805c,1U<<0},
	{VIDEO_CC_MVS0C_SHIFT_CLK,0x80dc,1U<<0},
};

/* GPU clock controller: the HLOS vote that keeps the GPU SMMU clocked. */
#define GPU_CC_HLOS1_VOTE_GPU_SMMU_CLK 17

static const acpi_clock_branch gpucc_sm8750_branches[]={
	{GPU_CC_HLOS1_VOTE_GPU_SMMU_CLK,0x7000,1U<<0},
};

static const acpi_clock_controller gcc_sm8750={
	.compatible="qcom,sm8750-gcc",
	.branches=gcc_sm8750_branches,
	.count=ARRAY_SIZE(gcc_sm8750_branches),
};

static const acpi_clock_controller dispcc_sm8750={
	.compatible="qcom,sm8750-dispcc",
	.branches=dispcc_sm8750_branches,
	.count=ARRAY_SIZE(dispcc_sm8750_branches),
};

static const acpi_clock_controller videocc_sm8750={
	.compatible="qcom,sm8750-videocc",
	.branches=videocc_sm8750_branches,
	.count=ARRAY_SIZE(videocc_sm8750_branches),
};

static const acpi_clock_controller gpucc_sm8750={
	.compatible="qcom,sm8750-gpucc",
	.branches=gpucc_sm8750_branches,
	.count=ARRAY_SIZE(gpucc_sm8750_branches),
};

const acpi_clock_controller*const acpi_clock_controllers[]={
	&gcc_sm8750,
	&dispcc_sm8750,
	&videocc_sm8750,
	&gpucc_sm8750,
};

const size_t acpi_clock_controller_count=ARRAY_SIZE(acpi_clock_controllers);
