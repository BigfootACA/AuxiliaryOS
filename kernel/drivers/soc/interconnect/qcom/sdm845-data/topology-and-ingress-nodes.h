
/* Derived from Linux qcom,sdm845.h and drivers/interconnect/qcom/sdm845.c. */
#ifndef KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_SDM845_DATA_TOPOLOGY_AND_INGRESS_NODES_H
#define KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_SDM845_DATA_TOPOLOGY_AND_INGRESS_NODES_H

#include<kernel/soc/qcom/icc-rpmh.h>

#define MASTER_A1NOC_CFG  0
#define MASTER_TSIF   1
#define MASTER_SDCC_2   2
#define MASTER_SDCC_4   3
#define MASTER_UFS_CARD   4
#define MASTER_UFS_MEM   5
#define MASTER_PCIE_0   6
#define SLAVE_A1NOC_SNOC  7
#define SLAVE_SERVICE_A1NOC  8
#define SLAVE_ANOC_PCIE_A1NOC_SNOC 9
#define MASTER_QUP_1   10
#define MASTER_A2NOC_CFG  0
#define MASTER_QDSS_BAM   1
#define MASTER_CNOC_A2NOC  2
#define MASTER_CRYPTO   3
#define MASTER_IPA   4
#define MASTER_PCIE_1   5
#define MASTER_QDSS_ETR   6
#define MASTER_USB3_0   7
#define MASTER_USB3_1   8
#define SLAVE_A2NOC_SNOC  9
#define SLAVE_ANOC_PCIE_SNOC  10
#define SLAVE_SERVICE_A2NOC  11
#define MASTER_QUP_2   12
#define MASTER_SPDM   0
#define MASTER_TIC   1
#define MASTER_SNOC_CNOC  2
#define MASTER_QDSS_DAP   3
#define SLAVE_A1NOC_CFG   4
#define SLAVE_A2NOC_CFG   5
#define SLAVE_AOP   6
#define SLAVE_AOSS   7
#define SLAVE_CAMERA_CFG  8
#define SLAVE_CLK_CTL   9
#define SLAVE_CDSP_CFG   10
#define SLAVE_RBCPR_CX_CFG  11
#define SLAVE_CRYPTO_0_CFG  12
#define SLAVE_DCC_CFG   13
#define SLAVE_CNOC_DDRSS  14
#define SLAVE_DISPLAY_CFG  15
#define SLAVE_GLM   16
#define SLAVE_GFX3D_CFG   17
#define SLAVE_IMEM_CFG   18
#define SLAVE_IPA_CFG   19
#define SLAVE_CNOC_MNOC_CFG  20
#define SLAVE_PCIE_0_CFG  21
#define SLAVE_PCIE_1_CFG  22
#define SLAVE_PDM   23
#define SLAVE_SOUTH_PHY_CFG  24
#define SLAVE_PIMEM_CFG   25
#define SLAVE_PRNG   26
#define SLAVE_QDSS_CFG   27
#define SLAVE_BLSP_2   28
#define SLAVE_BLSP_1   29
#define SLAVE_SDCC_2   30
#define SLAVE_SDCC_4   31
#define SLAVE_SNOC_CFG   32
#define SLAVE_SPDM_WRAPPER  33
#define SLAVE_SPSS_CFG   34
#define SLAVE_TCSR   35
#define SLAVE_TLMM_NORTH  36
#define SLAVE_TLMM_SOUTH  37
#define SLAVE_TSIF   38
#define SLAVE_UFS_CARD_CFG  39
#define SLAVE_UFS_MEM_CFG  40
#define SLAVE_USB3_0   41
#define SLAVE_USB3_1   42
#define SLAVE_VENUS_CFG   43
#define SLAVE_VSENSE_CTRL_CFG  44
#define SLAVE_CNOC_A2NOC  45
#define SLAVE_SERVICE_CNOC  46
#define MASTER_CNOC_DC_NOC  0
#define SLAVE_LLCC_CFG   1
#define SLAVE_MEM_NOC_CFG  2
#define MASTER_APPSS_PROC  0
#define MASTER_GNOC_CFG   1
#define SLAVE_GNOC_SNOC   2
#define SLAVE_GNOC_MEM_NOC  3
#define SLAVE_SERVICE_GNOC  4
#define MASTER_TCU_0   0
#define MASTER_MEM_NOC_CFG  1
#define MASTER_GNOC_MEM_NOC  2
#define MASTER_MNOC_HF_MEM_NOC  3
#define MASTER_MNOC_SF_MEM_NOC  4
#define MASTER_SNOC_GC_MEM_NOC  5
#define MASTER_SNOC_SF_MEM_NOC  6
#define MASTER_GFX3D   7
#define SLAVE_MSS_PROC_MS_MPU_CFG 8
#define SLAVE_MEM_NOC_GNOC  9
#define SLAVE_LLCC   10
#define SLAVE_MEM_NOC_SNOC  11
#define SLAVE_SERVICE_MEM_NOC  12
#define MASTER_LLCC   13
#define SLAVE_EBI1   14
#define MASTER_CNOC_MNOC_CFG  0
#define MASTER_CAMNOC_HF0  1
#define MASTER_CAMNOC_HF1  2
#define MASTER_CAMNOC_SF  3
#define MASTER_MDP0   4
#define MASTER_MDP1   5
#define MASTER_ROTATOR   6
#define MASTER_VIDEO_P0   7
#define MASTER_VIDEO_P1   8
#define MASTER_VIDEO_PROC  9
#define SLAVE_MNOC_SF_MEM_NOC  10
#define SLAVE_MNOC_HF_MEM_NOC  11
#define SLAVE_SERVICE_MNOC  12
#define MASTER_CAMNOC_HF0_UNCOMP 13
#define MASTER_CAMNOC_HF1_UNCOMP 14
#define MASTER_CAMNOC_SF_UNCOMP  15
#define SLAVE_CAMNOC_UNCOMP  16
#define MASTER_SNOC_CFG   0
#define MASTER_A1NOC_SNOC  1
#define MASTER_A2NOC_SNOC  2
#define MASTER_GNOC_SNOC  3
#define MASTER_MEM_NOC_SNOC  4
#define MASTER_ANOC_PCIE_SNOC  5
#define MASTER_PIMEM   6
#define MASTER_GIC   7
#define SLAVE_APPSS   8
#define SLAVE_SNOC_CNOC   9
#define SLAVE_SNOC_MEM_NOC_GC  10
#define SLAVE_SNOC_MEM_NOC_SF  11
#define SLAVE_IMEM   12
#define SLAVE_PCIE_0   13
#define SLAVE_PCIE_1   14
#define SLAVE_PIMEM   15
#define SLAVE_SERVICE_SNOC  16
#define SLAVE_QDSS_STM   17
#define SLAVE_TCU   18
static struct qcom_icc_node qhm_a1noc_cfg;
static struct qcom_icc_node qhm_qup1;
static struct qcom_icc_node qhm_tsif;
static struct qcom_icc_node xm_sdc2;
static struct qcom_icc_node xm_sdc4;
static struct qcom_icc_node xm_ufs_card;
static struct qcom_icc_node xm_ufs_mem;
static struct qcom_icc_node xm_pcie_0;
static struct qcom_icc_node qhm_a2noc_cfg;
static struct qcom_icc_node qhm_qdss_bam;
static struct qcom_icc_node qhm_qup2;
static struct qcom_icc_node qnm_cnoc;
static struct qcom_icc_node qxm_crypto;
static struct qcom_icc_node qxm_ipa;
static struct qcom_icc_node xm_pcie3_1;
static struct qcom_icc_node xm_qdss_etr;
static struct qcom_icc_node xm_usb3_0;
static struct qcom_icc_node xm_usb3_1;
static struct qcom_icc_node qxm_camnoc_hf0_uncomp;
static struct qcom_icc_node qxm_camnoc_hf1_uncomp;
static struct qcom_icc_node qxm_camnoc_sf_uncomp;
static struct qcom_icc_node qhm_spdm;
static struct qcom_icc_node qhm_tic;
static struct qcom_icc_node qnm_snoc;
static struct qcom_icc_node xm_qdss_dap;
static struct qcom_icc_node qhm_cnoc;
static struct qcom_icc_node acm_l3;
static struct qcom_icc_node pm_gnoc_cfg;
static struct qcom_icc_node llcc_mc;
static struct qcom_icc_node acm_tcu;
static struct qcom_icc_node qhm_memnoc_cfg;
static struct qcom_icc_node qnm_apps;
static struct qcom_icc_node qnm_mnoc_hf;
static struct qcom_icc_node qnm_mnoc_sf;
static struct qcom_icc_node qnm_snoc_gc;
static struct qcom_icc_node qnm_snoc_sf;
static struct qcom_icc_node qxm_gpu;
static struct qcom_icc_node qhm_mnoc_cfg;
static struct qcom_icc_node qxm_camnoc_hf0;
static struct qcom_icc_node qxm_camnoc_hf1;
static struct qcom_icc_node qxm_camnoc_sf;
static struct qcom_icc_node qxm_mdp0;
static struct qcom_icc_node qxm_mdp1;
static struct qcom_icc_node qxm_rot;
static struct qcom_icc_node qxm_venus0;
static struct qcom_icc_node qxm_venus1;
static struct qcom_icc_node qxm_venus_arm9;
static struct qcom_icc_node qhm_snoc_cfg;
static struct qcom_icc_node qnm_aggre1_noc;
static struct qcom_icc_node qnm_aggre2_noc;
static struct qcom_icc_node qnm_gladiator_sodv;
static struct qcom_icc_node qnm_memnoc;
static struct qcom_icc_node qnm_pcie_anoc;
static struct qcom_icc_node qxm_pimem;
static struct qcom_icc_node xm_gic;
static struct qcom_icc_node qns_a1noc_snoc;
static struct qcom_icc_node srvc_aggre1_noc;
static struct qcom_icc_node qns_pcie_a1noc_snoc;
static struct qcom_icc_node qns_a2noc_snoc;
static struct qcom_icc_node qns_pcie_snoc;
static struct qcom_icc_node srvc_aggre2_noc;
static struct qcom_icc_node qns_camnoc_uncomp;
static struct qcom_icc_node qhs_a1_noc_cfg;
static struct qcom_icc_node qhs_a2_noc_cfg;
static struct qcom_icc_node qhs_aop;
static struct qcom_icc_node qhs_aoss;
static struct qcom_icc_node qhs_camera_cfg;
static struct qcom_icc_node qhs_clk_ctl;
static struct qcom_icc_node qhs_compute_dsp_cfg;
static struct qcom_icc_node qhs_cpr_cx;
static struct qcom_icc_node qhs_crypto0_cfg;
static struct qcom_icc_node qhs_dcc_cfg;
static struct qcom_icc_node qhs_ddrss_cfg;
static struct qcom_icc_node qhs_display_cfg;
static struct qcom_icc_node qhs_glm;
static struct qcom_icc_node qhs_gpuss_cfg;
static struct qcom_icc_node qhs_imem_cfg;
static struct qcom_icc_node qhs_ipa;
static struct qcom_icc_node qhs_mnoc_cfg;
static struct qcom_icc_node qhs_pcie0_cfg;
static struct qcom_icc_node qhs_pcie_gen3_cfg;
static struct qcom_icc_node qhs_pdm;
static struct qcom_icc_node qhs_phy_refgen_south;
static struct qcom_icc_node qhs_pimem_cfg;
static struct qcom_icc_node qhs_prng;
static struct qcom_icc_node qhs_qdss_cfg;
static struct qcom_icc_node qhs_qupv3_north;
static struct qcom_icc_node qhs_qupv3_south;
static struct qcom_icc_node qhs_sdc2;
static struct qcom_icc_node qhs_sdc4;
static struct qcom_icc_node qhs_snoc_cfg;
static struct qcom_icc_node qhs_spdm;
static struct qcom_icc_node qhs_spss_cfg;
static struct qcom_icc_node qhs_tcsr;
static struct qcom_icc_node qhs_tlmm_north;
static struct qcom_icc_node qhs_tlmm_south;
static struct qcom_icc_node qhs_tsif;
static struct qcom_icc_node qhs_ufs_card_cfg;
static struct qcom_icc_node qhs_ufs_mem_cfg;
static struct qcom_icc_node qhs_usb3_0;
static struct qcom_icc_node qhs_usb3_1;
static struct qcom_icc_node qhs_venus_cfg;
static struct qcom_icc_node qhs_vsense_ctrl_cfg;
static struct qcom_icc_node qns_cnoc_a2noc;
static struct qcom_icc_node srvc_cnoc;
static struct qcom_icc_node qhs_llcc;
static struct qcom_icc_node qhs_memnoc;
static struct qcom_icc_node qns_gladiator_sodv;
static struct qcom_icc_node qns_gnoc_memnoc;
static struct qcom_icc_node srvc_gnoc;
static struct qcom_icc_node ebi;
static struct qcom_icc_node qhs_mdsp_ms_mpu_cfg;
static struct qcom_icc_node qns_apps_io;
static struct qcom_icc_node qns_llcc;
static struct qcom_icc_node qns_memnoc_snoc;
static struct qcom_icc_node srvc_memnoc;
static struct qcom_icc_node qns2_mem_noc;
static struct qcom_icc_node qns_mem_noc_hf;
static struct qcom_icc_node srvc_mnoc;
static struct qcom_icc_node qhs_apss;
static struct qcom_icc_node qns_cnoc;
static struct qcom_icc_node qns_memnoc_gc;
static struct qcom_icc_node qns_memnoc_sf;
static struct qcom_icc_node qxs_imem;
static struct qcom_icc_node qxs_pcie;
static struct qcom_icc_node qxs_pcie_gen3;
static struct qcom_icc_node qxs_pimem;
static struct qcom_icc_node srvc_snoc;
static struct qcom_icc_node xs_qdss_stm;
static struct qcom_icc_node xs_sys_tcu_cfg;

static struct qcom_icc_node qhm_a1noc_cfg = {
	.name = "qhm_a1noc_cfg",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &srvc_aggre1_noc },
};

static struct qcom_icc_node qhm_qup1 = {
	.name = "qhm_qup1",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node qhm_tsif = {
	.name = "qhm_tsif",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node xm_sdc2 = {
	.name = "xm_sdc2",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node xm_sdc4 = {
	.name = "xm_sdc4",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node xm_ufs_card = {
	.name = "xm_ufs_card",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node xm_ufs_mem = {
	.name = "xm_ufs_mem",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node xm_pcie_0 = {
	.name = "xm_pcie_0",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_pcie_a1noc_snoc },
};

static struct qcom_icc_node qhm_a2noc_cfg = {
	.name = "qhm_a2noc_cfg",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &srvc_aggre2_noc },
};

static struct qcom_icc_node qhm_qdss_bam = {
	.name = "qhm_qdss_bam",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

static struct qcom_icc_node qhm_qup2 = {
	.name = "qhm_qup2",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

static struct qcom_icc_node qnm_cnoc = {
	.name = "qnm_cnoc",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

static struct qcom_icc_node qxm_crypto = {
	.name = "qxm_crypto",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

static struct qcom_icc_node qxm_ipa = {
	.name = "qxm_ipa",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

static struct qcom_icc_node xm_pcie3_1 = {
	.name = "xm_pcie3_1",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_pcie_snoc },
};

static struct qcom_icc_node xm_qdss_etr = {
	.name = "xm_qdss_etr",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

static struct qcom_icc_node xm_usb3_0 = {
	.name = "xm_usb3_0",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

static struct qcom_icc_node xm_usb3_1 = {
	.name = "xm_usb3_1",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

static struct qcom_icc_node qxm_camnoc_hf0_uncomp = {
	.name = "qxm_camnoc_hf0_uncomp",
	.channels = 1,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_camnoc_uncomp },
};

static struct qcom_icc_node qxm_camnoc_hf1_uncomp = {
	.name = "qxm_camnoc_hf1_uncomp",
	.channels = 1,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_camnoc_uncomp },
};

static struct qcom_icc_node qxm_camnoc_sf_uncomp = {
	.name = "qxm_camnoc_sf_uncomp",
	.channels = 1,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_camnoc_uncomp },
};

static struct qcom_icc_node qhm_spdm = {
	.name = "qhm_spdm",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &qns_cnoc_a2noc },
};

#endif
