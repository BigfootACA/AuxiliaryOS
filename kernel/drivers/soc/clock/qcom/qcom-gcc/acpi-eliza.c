/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Eliza clock branches the published devices ask for. */

#include<kernel/firmware/acpi-dt.h>
#include"acpi.h"

/*
 * Upstream and the vendor tree number the same branches differently, so each
 * row carries both: name, upstream index, vendor index, register, bit.
 */
#define ELIZA_GCC(X) \
	X(GCC_AGGRE_NOC_PCIE_AXI_CLK,0,7,0x52000,30) \
	X(GCC_AGGRE_UFS_PHY_AXI_CLK,1,8,0x770f4,0) \
	X(GCC_AGGRE_USB3_PRIM_AXI_CLK,2,9,0x39094,0) \
	X(GCC_CFG_NOC_USB3_PRIM_AXI_CLK,10,18,0x39090,0) \
	X(GCC_CNOC_PCIE_SF_AXI_CLK,11,20,0x52008,6) \
	X(GCC_DDRSS_PCIE_SF_QTB_CLK,13,22,0x52000,19) \
	X(GCC_DISP_HF_AXI_CLK,15,24,0x27008,0) \
	X(GCC_PCIE_0_AUX_CLK,34,35,0x52008,3) \
	X(GCC_PCIE_0_CFG_AHB_CLK,36,37,0x52008,2) \
	X(GCC_PCIE_0_MSTR_AXI_CLK,37,38,0x52008,1) \
	X(GCC_PCIE_0_SLV_AXI_CLK,44,45,0x52008,0) \
	X(GCC_PCIE_0_SLV_Q2A_AXI_CLK,45,46,0x52008,5) \
	X(GCC_QUPV3_WRAP1_S0_CLK,75,76,0x52008,22) \
	X(GCC_QUPV3_WRAP1_S1_CLK,77,78,0x52008,23) \
	X(GCC_QUPV3_WRAP1_S2_CLK,79,80,0x52008,24) \
	X(GCC_QUPV3_WRAP1_S3_CLK,81,82,0x52008,25) \
	X(GCC_QUPV3_WRAP1_S4_CLK,83,84,0x52008,26) \
	X(GCC_QUPV3_WRAP1_S5_CLK,85,86,0x52008,27) \
	X(GCC_QUPV3_WRAP1_S6_CLK,87,88,0x52008,28) \
	X(GCC_QUPV3_WRAP1_S7_CLK,89,90,0x52010,16) \
	X(GCC_QUPV3_WRAP2_S0_CLK,93,97,0x52010,4) \
	X(GCC_QUPV3_WRAP2_S1_CLK,95,99,0x52010,5) \
	X(GCC_QUPV3_WRAP2_S2_CLK,97,101,0x52010,6) \
	X(GCC_QUPV3_WRAP2_S3_CLK,99,103,0x52010,7) \
	X(GCC_QUPV3_WRAP2_S4_CLK,101,105,0x52010,8) \
	X(GCC_QUPV3_WRAP2_S5_CLK,103,107,0x52010,9) \
	X(GCC_QUPV3_WRAP2_S6_CLK,105,109,0x52010,10) \
	X(GCC_QUPV3_WRAP2_S7_CLK,107,111,0x52010,17) \
	X(GCC_QUPV3_WRAP_1_M_AHB_CLK,109,113,0x52008,20) \
	X(GCC_QUPV3_WRAP_1_S_AHB_CLK,110,114,0x52008,21) \
	X(GCC_QUPV3_WRAP_2_M_AHB_CLK,111,117,0x52010,2) \
	X(GCC_QUPV3_WRAP_2_S_AHB_CLK,112,118,0x52010,1) \
	X(GCC_SDCC2_AHB_CLK,118,124,0x14014,0) \
	X(GCC_SDCC2_APPS_CLK,119,125,0x14004,0) \
	X(GCC_UFS_PHY_AHB_CLK,121,127,0x77028,0) \
	X(GCC_UFS_PHY_AXI_CLK,122,128,0x77018,0) \
	X(GCC_UFS_PHY_ICE_CORE_CLK,124,130,0x7707c,0) \
	X(GCC_UFS_PHY_PHY_AUX_CLK,126,132,0x770bc,0) \
	X(GCC_UFS_PHY_RX_SYMBOL_0_CLK,128,134,0x77030,0) \
	X(GCC_UFS_PHY_RX_SYMBOL_1_CLK,130,136,0x770d8,0) \
	X(GCC_UFS_PHY_TX_SYMBOL_0_CLK,132,138,0x7702c,0) \
	X(GCC_UFS_PHY_UNIPRO_CORE_CLK,134,140,0x7706c,0) \
	X(GCC_USB30_PRIM_MASTER_CLK,137,143,0x39018,0) \
	X(GCC_USB30_PRIM_MOCK_UTMI_CLK,139,145,0x3902c,0) \
	X(GCC_USB30_PRIM_SLEEP_CLK,142,148,0x39028,0) \
	X(GCC_VIDEO_AXI0_CLK,149,155,0x32018,0) \
	X(GCC_VIDEO_AXI1_CLK,150,156,0x32028,0)

#define ELIZA_VIDEOCC(X) \
	X(VIDEO_CC_MVS0_CLK,2,3,0x80a0,0) \
	X(VIDEO_CC_MVS0_SHIFT_CLK,5,6,0x8144,0) \
	X(VIDEO_CC_MVS0C_CLK,6,7,0x804c,0) \
	X(VIDEO_CC_MVS0C_SHIFT_CLK,8,9,0x8148,0)

/* The HLOS vote that keeps the GPU SMMU clocked. */
#define ELIZA_GPUCC(X) \
	X(GPU_CC_HLOS1_VOTE_GPU_SMMU_CLK,12,14,0x7000,0)

#define UPSTREAM_BRANCH(_name,_upstream,_vendor,_offset,_bit) {_upstream,_offset,1U<<_bit},
#define VENDOR_BRANCH(_name,_upstream,_vendor,_offset,_bit) {_vendor,_offset,1U<<_bit},

static const acpi_clock_branch gcc_upstream[]={ELIZA_GCC(UPSTREAM_BRANCH)};
static const acpi_clock_branch gcc_vendor[]={ELIZA_GCC(VENDOR_BRANCH)};
static const acpi_clock_branch videocc_upstream[]={ELIZA_VIDEOCC(UPSTREAM_BRANCH)};
static const acpi_clock_branch videocc_vendor[]={ELIZA_VIDEOCC(VENDOR_BRANCH)};
static const acpi_clock_branch gpucc_upstream[]={ELIZA_GPUCC(UPSTREAM_BRANCH)};
static const acpi_clock_branch gpucc_vendor[]={ELIZA_GPUCC(VENDOR_BRANCH)};

/* Both bindings number the display branches alike. */
static const acpi_clock_branch dispcc[]={
	{9,0x80b0,1U<<0},  /* DISP_CC_MDSS_AHB_CLK */
	{11,0x8034,1U<<0}, /* DISP_CC_MDSS_BYTE0_CLK */
	{14,0x8038,1U<<0}, /* DISP_CC_MDSS_BYTE0_INTF_CLK */
	{15,0x803c,1U<<0}, /* DISP_CC_MDSS_BYTE1_CLK */
	{18,0x8040,1U<<0}, /* DISP_CC_MDSS_BYTE1_INTF_CLK */
	{19,0x8064,1U<<0}, /* DISP_CC_MDSS_DPTX0_AUX_CLK */
	{22,0x804c,1U<<0}, /* DISP_CC_MDSS_DPTX0_LINK_CLK */
	{25,0x8054,1U<<0}, /* DISP_CC_MDSS_DPTX0_LINK_INTF_CLK */
	{26,0x805c,1U<<0}, /* DISP_CC_MDSS_DPTX0_PIXEL0_CLK */
	{63,0x8044,1U<<0}, /* DISP_CC_MDSS_ESC0_CLK */
	{65,0x8048,1U<<0}, /* DISP_CC_MDSS_ESC1_CLK */
	{76,0x8010,1U<<0}, /* DISP_CC_MDSS_MDP_CLK */
	{79,0x8020,1U<<0}, /* DISP_CC_MDSS_MDP_LUT_CLK */
	{90,0x8030,1U<<0}, /* DISP_CC_MDSS_VSYNC_CLK */
};

#define CONTROLLER(_compatible,_branches) {.compatible=_compatible,.branches=_branches,.count=ARRAY_SIZE(_branches)}

static const acpi_clock_controller controllers[]={
	CONTROLLER("qcom,eliza-gcc",gcc_upstream),
	CONTROLLER("qcom,kera-gcc",gcc_vendor),
	CONTROLLER("qcom,eliza-dispcc",dispcc),
	CONTROLLER("qcom,kera-dispcc",dispcc),
	CONTROLLER("qcom,eliza-videocc",videocc_upstream),
	CONTROLLER("qcom,tuna-videocc",videocc_vendor),
	CONTROLLER("qcom,eliza-gpucc",gpucc_upstream),
	CONTROLLER("qcom,kera-gpucc",gpucc_vendor),
};

const acpi_clock_soc acpi_clock_eliza={controllers,ARRAY_SIZE(controllers)};
