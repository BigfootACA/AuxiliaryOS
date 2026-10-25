/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * ID mapping adapted from the downstream global ID binding.
 */
#ifndef KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_KAANAPALI_DATA_DOWNSTREAM_IDS_H
#define KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_KAANAPALI_DATA_DOWNSTREAM_IDS_H

/* Downstream numbers nodes globally; each provider maps only the IDs it owns. */
static const qcom_icc_id_map kaanapali_aggre_noc_downstream_ids[]={
	{4,MASTER_QSPI_0}, {5,MASTER_QUP_2}, {6,MASTER_QUP_3}, {7,MASTER_QUP_4},
	{47,MASTER_CRYPTO}, {48,MASTER_IPA}, {49,MASTER_QUP_1}, {50,MASTER_SOCCP_PROC},
	{51,MASTER_SP}, {54,MASTER_QDSS_ETR}, {55,MASTER_QDSS_ETR_1}, {56,MASTER_SDCC_2},
	{57,MASTER_SDCC_4}, {58,MASTER_UFS_MEM}, {59,MASTER_USB3}, {549,SLAVE_A1NOC_SNOC},
	{550,SLAVE_A2NOC_SNOC},
};

static const qcom_icc_id_map kaanapali_clk_virt_downstream_ids[]={
	{42,MASTER_QUP_CORE_0}, {43,MASTER_QUP_CORE_1}, {44,MASTER_QUP_CORE_2}, {45,MASTER_QUP_CORE_3},
	{46,MASTER_QUP_CORE_4}, {567,SLAVE_QUP_CORE_0}, {568,SLAVE_QUP_CORE_1}, {569,SLAVE_QUP_CORE_2},
	{570,SLAVE_QUP_CORE_3}, {571,SLAVE_QUP_CORE_4},
};

static const qcom_icc_id_map kaanapali_cnoc_cfg_downstream_ids[]={
	{39,MASTER_CNOC_CFG}, {513,SLAVE_AHB2PHY_SOUTH}, {514,SLAVE_AHB2PHY_NORTH}, {516,SLAVE_CAMERA_CFG},
	{517,SLAVE_CLK_CTL}, {518,SLAVE_CRYPTO_0_CFG}, {519,SLAVE_DISPLAY_CFG}, {520,SLAVE_EVA_CFG},
	{521,SLAVE_GFX3D_CFG}, {522,SLAVE_I2C}, {523,SLAVE_I3C_IBI0_CFG}, {524,SLAVE_I3C_IBI1_CFG},
	{525,SLAVE_IMEM_CFG}, {527,SLAVE_IPC_ROUTER_CFG}, {529,SLAVE_CNOC_MSS}, {530,SLAVE_PCIE_CFG},
	{531,SLAVE_PRNG}, {532,SLAVE_QDSS_CFG}, {533,SLAVE_QSPI_0}, {534,SLAVE_QUP_1},
	{535,SLAVE_QUP_2}, {536,SLAVE_QUP_3}, {537,SLAVE_QUP_4}, {538,SLAVE_SDCC_2},
	{539,SLAVE_SDCC_4}, {541,SLAVE_SPSS_CFG}, {542,SLAVE_TCSR}, {543,SLAVE_TLMM},
	{545,SLAVE_UFS_MEM_CFG}, {546,SLAVE_USB3}, {547,SLAVE_VENUS_CFG}, {548,SLAVE_VSENSE_CTRL_CFG},
	{565,SLAVE_CNOC_MNOC_CFG}, {566,SLAVE_PCIE_ANOC_CFG}, {577,SLAVE_QDSS_STM}, {578,SLAVE_TCU},
};

static const qcom_icc_id_map kaanapali_cnoc_main_downstream_ids[]={
	{16,MASTER_GEM_NOC_CNOC}, {17,MASTER_GEM_NOC_PCIE_SNOC}, {515,SLAVE_AOSS}, {526,SLAVE_IPA_CFG},
	{528,SLAVE_IPC_ROUTER_FENCE}, {540,SLAVE_SOCCP}, {544,SLAVE_TME_CFG}, {551,SLAVE_APPSS},
	{563,SLAVE_CNOC_CFG}, {564,SLAVE_DDRSS_CFG}, {572,SLAVE_BOOT_IMEM}, {573,SLAVE_IMEM},
	{576,SLAVE_PCIE_0},
};

static const qcom_icc_id_map kaanapali_gem_noc_downstream_ids[]={
	{0,MASTER_GPU_TCU}, {1,MASTER_SYS_TCU}, {2,MASTER_APPSS_PROC}, {18,MASTER_GFX3D},
	{19,MASTER_LPASS_GEM_NOC}, {24,MASTER_MSS_PROC}, {26,MASTER_MNOC_HF_MEM_NOC}, {27,MASTER_MNOC_SF_MEM_NOC},
	{29,MASTER_COMPUTE_NOC}, {30,MASTER_ANOC_PCIE_GEM_NOC}, {31,MASTER_QPACE}, {32,MASTER_SNOC_SF_MEM_NOC},
	{38,MASTER_WLAN_Q6}, {52,MASTER_GIC}, {552,SLAVE_GEM_NOC_CNOC}, {554,SLAVE_LLCC},
	{561,SLAVE_MEM_NOC_PCIE_SNOC},
};

static const qcom_icc_id_map kaanapali_lpass_ag_noc_downstream_ids[]={
	{21,MASTER_LPIAON_NOC}, {555,SLAVE_LPASS_GEM_NOC},
};

static const qcom_icc_id_map kaanapali_lpass_lpiaon_noc_downstream_ids[]={
	{20,MASTER_LPASS_LPINOC}, {556,SLAVE_LPIAON_NOC_LPASS_AG_NOC},
};

static const qcom_icc_id_map kaanapali_lpass_lpicx_noc_downstream_ids[]={
	{22,MASTER_LPASS_PROC}, {557,SLAVE_LPICX_NOC_LPIAON_NOC},
};

static const qcom_icc_id_map kaanapali_mc_virt_downstream_ids[]={
	{3,MASTER_LLCC}, {512,SLAVE_EBI1},
};

/* These virtual IDs use CRM or camera/display voters, so they cannot alias EBI1. */
static const uint16_t kaanapali_mc_virt_unsupported_ids[]={
	1512,2512,3512,4512,5512,6512,7512,8512,
	9512,10512,11512,12512,13512,14512,
};

static const qcom_icc_id_map kaanapali_mmss_noc_downstream_ids[]={
	{11,MASTER_CAMNOC_HF}, {12,MASTER_CAMNOC_NRT_ICP_SF}, {13,MASTER_CAMNOC_RT_CDM_SF}, {14,MASTER_CAMNOC_SF},
	{23,MASTER_MDP}, {25,MASTER_MDSS_DCP}, {33,MASTER_CDSP_HCP}, {34,MASTER_VIDEO_CV_PROC},
	{35,MASTER_VIDEO_EVA}, {36,MASTER_VIDEO_MVP}, {37,MASTER_VIDEO_V_PROC}, {40,MASTER_CNOC_MNOC_CFG},
	{558,SLAVE_MNOC_HF_MEM_NOC}, {559,SLAVE_MNOC_SF_MEM_NOC}, {574,SLAVE_SERVICE_MNOC},
};

static const uint16_t kaanapali_mmss_noc_unsupported_ids[]={
	1001,2001,3001,5001,6001,7001,8001,
	9001,10001,11001,12001,13001,14001,
};

static const qcom_icc_id_map kaanapali_nsp_noc_downstream_ids[]={
	{28,MASTER_CDSP_PROC}, {560,SLAVE_CDSP_MEM_NOC},
};

static const qcom_icc_id_map kaanapali_pcie_anoc_downstream_ids[]={
	{41,MASTER_PCIE_ANOC_CFG}, {53,MASTER_PCIE_0}, {562,SLAVE_ANOC_PCIE_GEM_NOC}, {575,SLAVE_SERVICE_PCIE_ANOC},
};

static const uint16_t kaanapali_pcie_anoc_unsupported_ids[]={4003};

static const qcom_icc_id_map kaanapali_system_noc_downstream_ids[]={
	{8,MASTER_A1NOC_SNOC}, {9,MASTER_A2NOC_SNOC}, {10,MASTER_APSS_NOC}, {15,MASTER_CNOC_SNOC},
	{553,SLAVE_SNOC_GEM_NOC_SF},
};

#endif
